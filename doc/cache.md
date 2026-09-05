# 命令 / データキャッシュとラインバス

DDR3 (数十サイクルのレイテンシ) を前提にしたキャッシュ層。2026-09-04 実装。

## 構成

```
Core.ibus ──(rebase)──► ICache ──┐
                                 ├─► LineArbiter (D 優先) ─► LineBusIf ─► LineToBusBridge ─► Memory.dbus (BSRAM)
Core.dbus ─► DMemDecoder ─mem─► DCache ─┘                                  └─► (DDR3 コントローラ: LineBusIf slave を直接実装)
                        └─► Gpio / Uart / CLINT / PLIC / ... (非キャッシュ)
```

- `LineBusIf` (`src/line_bus_if.veryl`): `BusIf` と同じ規約 (valid/ready、
  posted write、rvalid はハンドシェイクの翌サイクル以降、1 outstanding) で
  ペイロードが 16 バイト。addr は 16 バイト境界、wstrb 16 bit、wdata/rdata
  128 bit。スレーブは受け付けた順に処理すること (posted write の後の read
  が書込済みデータを見る)。16 バイトは DDR3 x16 の BL8 1 バーストに一致。
- `ICache` (`src/icache.veryl`): direct-mapped、16 B ライン、既定 8 KiB、
  読出専用。ヒットはハンドシェイクの翌サイクルに `rvalid` (BSRAM `Memory`
  と同じレイテンシ)。FENCE.I (`Core.o_fence_i`) で valid ビット (FF) を
  一括クリア。リフィル中に無効化が来たらそのラインは valid にしない。
  **next-line 先読み** (`PREFETCH` パラメータ、既定 ON): あるラインへの
  アクセス後、次のラインが未キャッシュなら背景で先読みする。demand fill
  優先でラインバスは single-outstanding を維持し、先読みが outstanding でも
  ヒットは `bus.ready` を下げずに供給する。シーケンシャルなフェッチで
  容量ミスをヒットに変える。
- `DCache` (`src/dcache.veryl`): direct-mapped、16 B ライン、既定 4 KiB、
  **write-through / no-write-allocate**。書込はハンドシェイクで受け付け、
  翌サイクルにタグ比較 + ヒットならライン内ワードをパッチ、同時に 4 バイト
  strobe のライン書込をラインバスへ提示。ラインバスが受け取るまで `ready`
  を下げるので書込は常に 1 件のみ in flight。AMO/LR/SC は Core 側の RMW。
- `LineArbiter` (`src/line_arbiter.veryl`): D > I の固定優先。スレーブに
  提示した要求はハンドシェイクまでロック、読出応答は発行元へ返す。
- `LineToBusBridge` (`src/line_to_bus_bridge.veryl`): LineBusIf slave →
  BusIf master。読出は 32 bit × 4 回、書込は strobe が非ゼロのワードのみ。
- `BusDelayInserter` (`src/bus_delay_inserter.veryl`): シミュレーション
  用の固定レイテンシ挿入器。`Top.MEM_DELAY` で Memory の両ポートに入る。
- 記憶素子は `Memory` と同じ「アドレスレジスタ + 組合せ読出」スタイル
  (データ 4 ワードレーン × LINES、タグ配列) で Gowin の BSRAM 推論を狙う。

## コア側の変更

- `Core.o_fence_i`: FENCE.I のコミットで 1 パルス。FENCE.I は SFENCE.VMA /
  satp 書込と同様に IF/ID/EX をフラッシュして次命令を再フェッチする
  (古いラインからフェッチ済みの後続命令を捨てる)。FENCE は引き続き NOP
  (write-through なので不要)。
- キャッシュは物理アドレスで動く (MMU の後ろ)。PTW の PTE 読出も D-cache
  経由。SFENCE.VMA / satp 書込でキャッシュは無効化しない (物理タグ)。

## パラメータ

- `Top.ENABLE_CACHE` (既定 1、Tang Nano 9K ラッパーは 0)、`ICACHE_BYTES`
  (8192)、`DCACHE_BYTES` (4096)、`MEM_DELAY` (0)。
- `SimTop.ENABLE_CACHE` (既定 1): riscv-tests / `tb_core` の指向テストは
  キャッシュ込みで走る (`_slowbus` 版はブリッジの先に BusWaitInserter)。
- `sim/linux/tb_linux.sv`: `-GENABLE_CACHE=0` / `-GMEM_DELAY=20` で切替。

## 検証

- riscv-tests 全部 (`rv32ui-p-fence_i` が FENCE.I 無効化を検証) と
  `test_mmu` / `test_clint` / `test_plic` / `test_irq`。
- nommu Linux と OpenSBI + S-mode Linux を Spike lock-step (`+cosim`) で
  起動 (結果は下記)。

## 結果 (2026-09-04)

- riscv-tests 163/163 (キャッシュ込み、`_slowbus` 含む)、trace co-sim 74/74。
- OpenSBI + S-mode Linux を Spike lock-step で起動: ログインプロンプトまで
  5 億 6,538 万命令 / 43,157 トラップが不一致なし (25 億サイクル。BSRAM 直結の
  キャッシュ無し構成では 13 億サイクルだったので、ブリッジ経由の分だけ遅い)。
- nommu Linux (busybox 入り image2) も lock-step でログインしてシェルプロンプト
  まで 1 億 1,472 万命令が不一致なし (ログインプロンプトは 2.2 億サイクル)。
  `make nommu` の Image.ProfileTest は `/init` 後に UART 出力のない
  ベンチマークを回すので、無出力タイムアウトで止まるのは正常。

性能 (nommu Linux ブート、60M サイクルで retire した命令数、
`sim/linux/tb_linux.sv` を `-GMEM_DELAY=20` = ラインバス往復 40 サイクル相当
でビルド):

| 構成 | 命令数 / 60M cycles | 相対 |
|---|---|---|
| キャッシュ無し、遅延 0 (BSRAM 直結の現状) | 2,556 万 | 基準 (IPC 0.43) |
| キャッシュ無し、遅延 20 | 136 万 | 0.05 |
| I 8 KiB / D 4 KiB、遅延 20 | 575 万 | 0.22 |
| I 16 KiB / D 8 KiB、遅延 20 | 636 万 | 0.25 |
| I 32 KiB / D 16 KiB、遅延 20 | 704 万 | 0.28 |

次に I-cache の next-line 先読み単独の効果 (同一 80M サイクル、遅延 20、
`-GICACHE_PREFETCH` で A/B):

| 先読み | 命令数 / 80M cycles |
|---|---|
| OFF | 725 万 |
| ON  | 746 万 (+2.8%) |

- 効果が小さいのは、先読み (40 サイクル往復) が次ラインを使うまでに間に
  合わないことが多く、demand が常にバスを取るため。ライン長を伸ばすか
  深い (L+2 まで) 先読みが次の候補。正しさは lock-step (nommu ブート
  不一致なし) で確認済み。`ICACHE_PREFETCH=0` で無効化できる。
- 遅延 20 サイクルのメモリに対してキャッシュで 4.2 倍。それでも BSRAM
  直結の 1/4 で、ミス 1 回 = 40 サイクル超の往復がそのまま効いている。
  行フェッチの先読みは実装済 (上記、+2.8%)。残る候補は D-cache の
  write-through をノンブロッキングにする 1 段書込バッファだが、write-through
  ストアの「完了」を早めると FENCE.I 前に書込がメモリに届く保証が崩れ
  (I-cache 再フェッチが古いメモリを読む cross-cache ハザード)、順序保証の
  追加が要るため保留。
- BSRAM 直結 (遅延 0) ではキャッシュを挟むと `LineToBusBridge` の 4 ビート
  分だけ遅くなる (IPC 0.43 → 0.22) ので、Nano 9K 構成では無効のまま。

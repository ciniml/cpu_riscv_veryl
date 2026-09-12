# Spike + RTL ペリフェラルによる高速システムシミュレーション

**実装済み (2026-09-12, `sim/periph/`)**: `make linux-eth BR_OUT=...` が
**82 秒**で Linux 起動 → ドライバ → ping 3/3 まで完走 (フル RTL の
`sim/linux` は同じ試験に 75 分)。詳細は末尾の「実装と結果」。

## 動機

`sim/linux` の Verilator フルシステムシミュレーション (TopDdr3 = Core +
キャッシュ + DDR3 モデル + 周辺) は約 0.5 M cycle/s で、Linux が
ログインまで 1.8 G cycle ≈ 60 分、Ethernet ドライバの ping 試験まで
含めると 70 分かかる (2026-09-12 実測)。ペリフェラルとそのドライバの検証に
CPU の RTL は不要なので、**CPU を Spike (ISS) に置き換え、検証対象の
ペリフェラルだけを RTL のまま Verilator で回す**構成を作れば、
同じ Linux + ドライバのテストを数分に短縮できる。

## 既にある部品

- `sim/linux/cosim.cpp`: Spike の `processor_t` を同一プロセスで動かす
  lock-step 実装。`simif_t` を自前で実装しており (`cosim_sim_t`)、
  `addr_to_mem` で DRAM を、`mmio_load` / `mmio_store` で MMIO を
  受けている。`time` CSR は `s->time->sync(mtime)` で外部から与え、
  割込は `mip->backdoor_write_with_mask` で外部から立てている。つまり
  **「Spike の CPU + 外部メモリ/MMIO/割込/時刻」の枠組みは完成済み**で、
  現状は RTL の Core がマスタ、Spike が従。これを逆転させ Spike をマスタに
  すればよい。
- `sim/eth/rmii_host_model.sv` / `mdio_phy_model`: RMII の相手側と PHY の
  モデル (ARP/ICMP 応答)。`sim/sd/sd_spi_model.sv`、`sim/ddr3/ddr3_model.sv`。
- `DMemDecoder` + 各ペリフェラル (`BusIf` スレーブ)。

## 構成案

```
Spike processor_t (rv32imac, MSU, Sv32)  ── DRAM: cosim_sim_t::mem_ (128 MiB, C++ 配列)
        │ mmio_load / mmio_store (0x0200_0000 CLINT, 0x0C00_0000 PLIC, 0xA000_xxxx)
        ▼
Verilated SimPeriph (Veryl, src/sim_periph.veryl)
   = DMemDecoder + Uart + Clint + Plic + EthMac (+ SpiMaster, SdHostCtrl, Gpio, SysInfo)
   BusIf スレーブ 1 本を平ポート (valid/we/addr/wdata/wstrb/ready/rvalid/rdata) で公開、
   meip/seip/mtip/msip/mtime を出力
        │ UART TX  → stdout / 入力スクリプト (tb_linux と同じ +input)
        │ RMII     → rmii_host_model (SV、同じ Verilated モデル内)
        │ MDIO     → mdio_phy_model
        └ SPI      → sd_spi_model
```

- **メモリ**: Spike 側の C++ 配列 (DDR3 コントローラ・キャッシュは対象外)。
  fw_payload + DTB は `cosim_load_lanes` 相当で直接ロード、`pc=0x8000_0000`、
  `a1=DTB` は Spike のレジスタに直接設定 (bootrom / SD / UART ローダは不要)。
- **MMIO**: `mmio_load/store` の中で RTL に 1 トランザクションを発行し、
  `ready` → (読出なら `rvalid`) までクロックを進める。1 アクセス数サイクル。
- **時間の進め方**: Spike を N 命令 step する毎に RTL を M サイクル進める
  (既定 1:1、`+ratio` で可変)。RTL 側の CLINT が mtime を持ち、
  `s->time->sync(mtime)` で Spike の `time` CSR に反映、`mtip/msip/meip/seip`
  を毎バッチ `mip` に書く。PHY クロック (50 MHz) は RTL 内で 27 MHz と
  比率生成 (tb_linux と同じ)。
- **UART**: TX FIFO push を C++ から覗いて stdout へ (tb_linux と同じ方式)、
  入力は `+input` / `+input_after` を移植。
- **終了条件・ログ**: `+max_insns`、`+quiet_cycles`、コミットログ
  (Spike の `--log-commits` 形式、既存の `cosim_log`)。

## 期待される速度

| 項目 | 現状 (フル RTL) | Spike + RTL 周辺 |
|---|---|---|
| CPU | Core RTL、~0.5 M cycle/s | Spike、数十 M insn/s |
| 周辺 RTL | 全体の一部 | 小さい (EthMac + UART + PLIC + CLINT ≈ 数千 LUT 相当)、数 M cycle/s |
| Linux ログインまで | ~60 分 | 1:1 比率なら 1.8 G cycle / ~5 M cycle/s ≈ **6 分**、比率を 1:4 に落とせば 2 分以下 |
| ping/wget 試験込み | ~70 分 | **5〜10 分** |

RTL 側のサイクル数が支配的になるので、周辺の「時間分解能」を落とす
(命令 4 つに RTL 1 サイクル等) ほど速くなる。ドライバの機能検証には十分で、
タイミング依存 (FIFO オーバーフロー率など) は比率で調整できる。

## 検証できること / できないこと

- できる: ペリフェラル RTL のレジスタ意味論、割込経路 (PLIC ゲートウェイ →
  mip → ドライバ)、CDC を含む MAC の TX/RX、Linux ドライバとプロトコル
  スタック全体、UART/SD/SPI のドライバ。DDR3 実機で見つけた「10 s の
  request_module」のようなソフト側の問題も最初にここで見つかる。
- できない: Core / MMU / キャッシュ / DDR3 コントローラのバグ (これらは
  従来のフル RTL + lock-step で担保)。バスの正確なレイテンシ (PIO の性能
  評価には向かない)。
- 中間案: `Core` を RTL のまま、DDR3 モデルだけ C++ メモリに置き換える
  (`Memory` + `MEM_DELAY`) 案は既に `make linux` (非 DDR3) として存在し
  約 2 倍程度の効果。Spike 化の方が桁で効く。

## 実装ステップ (見積り)

1. `src/sim_periph.veryl`: `SimPeriph` モジュール (DMemDecoder + 周辺、
   平ポート)。`Top`/`TopDdr3` から周辺の配線を切り出すだけ。 (半日)
2. `sim/periph/`: Verilator `--cc` ビルド (現状の `--binary --timing`
   でなく C++ 主導)、`main.cpp` = Spike 初期化 (cosim.cpp から `cosim_sim_t`
   を流用) + メインループ + MMIO ブリッジ + UART/入力 + RMII/MDIO モデルの
   インスタンス (SV 側にまとめた `tb_periph.sv` を Verilate)。 (1〜2 日)
3. DTB は `riscv-veryl.dts` をそのまま使用 (CLINT/PLIC/UART/EthMac の
   アドレスは Spike に依存しない)。`make linux-spike` / `make linux-spike-eth`
   ターゲット。 (半日)
4. 妥当性: フル RTL の `make linux-eth` と同じ入力スクリプトで同じ結果
   (ping 3/3、カウンタ) を確認。lock-step 用の比較コードは使わない。

Spike 側で注意する点: `processor_t` の `mmio_load` は 1/2/4/8 バイトで
呼ばれる (UART は 1 バイトアクセス → `wstrb` に変換)、`sim_t` を使わないので
Spike 内蔵の CLINT/PLIC は生成されず衝突しない (cosim.cpp と同じ)、
`time` CSR は `sync()` で与える、`mip` の外部ビット (MEIP/SEIP/MTIP/MSIP) は
毎バッチ backdoor で上書きする (ドライバが `sip` を CSR で書く SSIP だけは
Spike に任せる)。

## 実装と結果 (2026-09-12)

- `src/sim_periph.veryl` = `SimPeriph`: DMemDecoder + Gpio / Uart / SysInfo /
  Plic / Clint / EthMac、その他のスロットは `BusStub`。バススレーブは平ポート。
- `sim/periph/tb_periph.sv`: Verilator トップ (`--cc`、タイミング構文なし)。
  SimPeriph + `rmii_host_model` + `mdio_phy_model`、UART の TX FIFO push を
  階層参照で取り出す。
- `sim/periph/main.cpp`: `processor_t` (rv32imac, MSU, Sv32) + 128 MiB DRAM
  (`simif_t::addr_to_mem`)、`mmio_load/store` → `bus_xfer()` (1 トランザク
  ション、ready/rvalid までクロック)、32 命令のバッチ毎に RTL を 32×ratio
  サイクル進め、`msip/mtip/meip/seip` を `mip` の backdoor へ、`mtime` を
  `time` CSR へ同期。UART 入力は tb_linux と同じ `+input` / `+input_after` /
  `+input_prompt` / `+input_gap` (バイト毎)、`+stop=<文字列>` で終了。
  `+log=<file>` (+`+log_from=<insn>`) で Spike のコミットログ。
- 実行: `cd sim/periph && make linux BR_OUT=~/work/rv32linux_sf` /
  `make linux-eth BR_OUT=...`。

| 試験 | フル RTL (`sim/linux`, DDR3=1) | Spike + RTL 周辺 |
|---|---|---|
| ログインまで | 約 60 分 | 約 25 s (4.5〜4.9 M insn/s、RTL 1 cycle/insn) |
| Linux + Ethernet ping 3/3 | 75 分 | **82 s** |
| バッチ 32 命令、MMIO 61 k 回 | — | MMIO 1 回 = 数サイクル |

踏んだ落とし穴:

1. **MMIO のバイトアドレス**: 最初はワード境界に丸めて転送していたが、
   UART は `addr[2:0]` でレジスタを選び読出はバイトを全レーンに複製する
   規約 (CPU は LB をそのままバスに出す) なので、Spike の `paddr` をそのまま
   バスに出し、データレーンはオフセットで選ぶ。丸めると LSR の代わりに MCR
   を読んで THRE 待ちで無出力になる。
2. **Spike の SEIP が固着する**: Spike は `mip.SEIP` にソフト書込ビット
   (`mvip.SEIP`) を持ち、読出で外部割込と OR する。OpenSBI のタイマ処理
   `csr_set(mip, STIP)` (CSRRS) が外部 SEIP=1 の瞬間に走ると OR 済みの値が
   `mvip.SEIP` に書き戻されて永久に立ったままになり、S 外部割込ストーム
   (PLIC claim が 0) で止まる — CsrUnit で直したのと同じ症状。バッチ毎に
   `st->mvip->write_with_mask(MIP_SEIP, 0)` で消す (ソフトが SEIP を意図的に
   立てることはない)。lock-step cosim も同じ穴を持つ可能性がある。
3. `+quiet_cycles` は起動中の `debug_vm_pgtable` (1.5 s ≈ 40 M cycle) より
   長く取る (200 M)。

限界 (設計どおり): Core / MMU / キャッシュ / DDR3 は検証対象外、バス
レイテンシは実機と異なる (PIO の性能評価には使えない)。

## 検討: Verilator `--sc` (SystemC) + TLM による高速化 (2026-09-12、採用見送り)

結論: **今回は採用しない**。理由と条件を記す (実測はしていない、Verilator の
仕様と構造からの判断)。

- `verilator --sc` は Verilated モジュールを SystemC の `sc_module` として
  包み、ポートを `sc_in`/`sc_out` にするだけで、**TLM ソケットは生成しない**。
  ピンレベルのまま SystemC カーネル (`sc_signal` のデルタサイクル、`sc_clock`)
  を通すぶん、`--cc` で C++ からクロックを直接叩く現行方式より
  1 サイクルあたりのオーバーヘッドは増える方向。速度目的で `--sc` に
  置き換える意味はない。
- TLM で速くなるのは「バスをピン単位でトグルする代わりに関数呼出 1 回で
  トランザクションを渡す」部分 (transaction-level) と、LT モデルの
  temporal decoupling (量子時間だけ先に走らせる) の 2 点。これは
  `sim/periph/main.cpp` が既に素の C++ でやっている: `mmio_load/store` →
  `bus_xfer()` が 1 トランザクション = TLM の `b_transport` 相当、32 命令
  バッチ + `+ratio` が量子 (quantum) 相当。SystemC を入れ直しても得られる
  速度は同じで、DUT が RTL である限り RTL の eval が支配する
  (現状 4.8 M insn/s ≈ 5 M RTL cycle/s、周辺 RTL の eval が主)。
- フル RTL (`sim/linux`) 側のボトルネックは Core + キャッシュ + DDR3
  モデルの RTL 評価そのもの (0.5 M cycle/s) で、バスを TLM 化しても
  変わらない。効くのは今回やった「CPU を ISS に置換」で、桁の改善は
  そこから来ている。
- SystemC/TLM が価値を持つ条件: (1) 他所の SystemC/TLM-2.0 IP モデル
  (DDR3 コントローラのモデル、QEMU-SystemC ブリッジ等) を繋ぎたい、
  (2) マスタが複数になり標準ソケットで配線を整理したい、(3) ペリフェラルを
  RTL でなく TLM 抽象モデルに置き換えて更に速くしたい (その場合 RTL 検証には
  ならない)。いずれも現状の目的 (自作 RTL 周辺 + Linux ドライバの検証) には
  該当しない。
- コスト: SystemC のインストールとビルド連携 (`SYSTEMC_INCLUDE`/`SYSTEMC_LIBDIR`)、
  TLM ソケット ↔ ピンレベルのトランザクタを自前で書く必要 (今の
  `bus_xfer` と同じものを SystemC 流儀で書き直すだけ)、Verilator の
  `--timing` 構文との組合せ制約の確認が必要。
- 将来もし更に速くしたい場合の順番: (a) `+ratio` を上げて RTL サイクルを
  間引く (周辺の時間分解能を落とす)、(b) RTL 周辺のうち検証対象でないものを
  C++ の簡易モデルに置換 (UART/CLINT/PLIC は Spike 側のモデルでもよい)、
  (c) Verilator の `--threads` / `-O3`。SystemC はこれらの後。

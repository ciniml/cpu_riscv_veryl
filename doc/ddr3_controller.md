# DDR3 コントローラ (Tang Primer 20K、Gowin IP 不使用)

Tang Primer 20K (GW2A-LV18PG256C8/I7) の SOM 上 DDR3 (H5TQ1G63EFR、1 Gbit x16 =
128 MiB) を、Gowin の暗号化 DDR3 IP を使わず GW2A の公開 IOLOGIC
プリミティブ (OSER8 / IDES8 / IOBUF) だけで駆動する自作コントローラ。CK / DQS の差動対はピン側の IO_TYPE=SSTL15D で扱う (RTL は P 側の単一ポート)。
「遅くてもよいので確実に動く」を優先し、DLL-off モード・BL8 固定・
クローズドページ (オートプリチャージ) で動かす。

| ファイル | 内容 |
|---|---|
| `src/ddr3_ctrl.veryl` | `Ddr3Ctrl` — LineBusIf スレーブ + 制御レジスタ + init / リフレッシュ / コマンド FSM + 書込パターン生成 + 読出キャプチャ + CDC |
| `src/ddr3_phy_gw2a.veryl` | `Ddr3PhyGw2a` — GW2A 用 PHY (OSER8 / IDES8 / IOBUF)。Gowin 合成専用 |
| `sim/ddr3/ddr3_model.sv` | Verilator 用 DDR3 振る舞いモデル (init / タイミング / DQS チェック付き) |
| `src/top_ddr3.veryl` | `TopDdr3` — Core + ICache/DCache + LineArbiter + bootrom BSRAM + Ddr3Ctrl + 周辺 (Primer 20K / Linux sim 用トップ) |
| `src/gowin_sim_models.veryl` | OSER8 / IDES8 / IOBUF の簡易モデル (Verilator が PHY を elaborate できるようにするだけ、合成には入れない) |
| `src/tb_ddr3.veryl` | `test_ddr3` (コントローラ単体)、`test_top_ddr3` (`test/data/ddr3_test.S` を Top で実行) |
| `eda/cpu_riscv_ddr3/` | Tang Primer 20K 向け合成プロジェクト |

## 1. 構成

```
CPU クロック (27 MHz)                     │ メモリクロック pclk (74.25 MHz = CK/2)
                                          │
LineBusIf ──► Ddr3Ctrl (CPU 側: 要求レジスタ + toggle 同期) ──► コマンド FSM ──► slot vectors ──► Ddr3PhyGw2a ──► DDR3 pins
BusIf (ctl) ─► 制御レジスタ                                    ◄── 読出履歴 ◄── IDES8 サンプル ◄──┘
```

* **バス**: `LineBusIf::slave` 1 本 (16 バイト = x16 デバイスの BL8 1 バースト)。
  valid/ready ハンドシェイク、posted write、rvalid はハンドシェイクの翌サイクル
  以降、outstanding 1。トランザクション処理中は `ready` を落とすので、posted
  write の後の read が書込済みデータを見る順序保証は自動的に満たす。部分書込は
  `wstrb` を DM ピンに変換 (read-modify-write 無し)。
* **クロック**: CPU 側と DDR3 側は非同期。要求 (addr/we/wstrb/wdata) を CPU 側
  レジスタに取り込んで toggle ビットを 2 段 FF で pclk 側へ渡し、完了で逆方向に
  toggle を返す。ペイロードは toggle が伝わる間安定なので単純コピーで良い
  (`unsafe (cdc)` ブロックに閉じ込めてある)。
* **スロットベクタ**: PHY との境界は「1 pclk = 8 スロット (= CK の 1/4)」の
  ベクタ。DQ は 128 bit (16 bit × 8 スロット)、DQS/DM は 16 bit (2 × 8)、出力
  イネーブルは 4 bit (2 スロット毎、OSER8 の TX に対応)。コマンドは pclk 毎に
  1 つだけで、常に最初の CK に置かれる (2 つ目の CK は DESELECT)。CK 自体は
  PHY が定数パターン `{0,0,1,1,0,0,1,1}` で生成し、立上りはスロット 2 と 6 の
  先頭 — コマンド変化 (スロット 0) から半 CK 後にサンプルされる。

### タイミング (CK = 148.5 MHz、実機 PLL: 27 MHz × 11 = 297 MHz fclk)

| 項目 | 値 |
|---|---|
| モード | DLL-off (MR1 A0 = 1)、CL = 6、CWL = 6、BL8 固定、WR = 6、ODT/RTT 無し |
| 書込 | WR から WL = 6 CK 後の CK 立上りに DQS の最初の立上り。DQS はプリアンブル 1 CK、DQ はスロット 1 つ (1/4 CK) ずらして DQS エッジ中心に置く (`data_slots()`)。ポストアンブル半 CK |
| 読出 | CL = 6 CK + tDQSCK + 配線遅延の後にデータ。DQS は使わず、全スロットでサンプルした DQ の 64 スロット履歴から `RD_SEL + 2b` 番目を拾う。`RD_SEL`/`RD_LAT` は初期化時のオートキャリブレーションで決まる (下記) |
| ACT→RD/WR | tRCD 13.75 ns → 2 pclk |
| WR→次 ACT | WL + BL8/2 + tWR + tRP → 8 pclk |
| RD→次 ACT | データ待ち (RD_LAT) と tRTP + tRP の長い方 |
| リフレッシュ | tREFI 7.8 µs 毎 (585 pclk) に REF、tRFC 160 ns 待つ。要求より優先 |
| 初期化 | RESET# L 200 µs → CKE L 500 µs → tXPR → MR2, MR3, MR1, MR0 (tMRD) → tMOD → ZQCL → tZQinit 512 CK |

全て `Ddr3Ctrl` のパラメータ (ps 単位) から pclk サイクル数に切り上げ計算する
ので、PLL を変えたら `PCLK_PS` だけ合わせればよい。

### アドレスマップ (デバイス内)

```
byte addr[26:0] (128 MiB)
  col  = {addr[10:4], 3'b000}   (BL8 境界)
  bank = addr[13:11]
  row  = addr[26:14]
```

`TopDdr3` では DRAM が 0x8000_0000 起点 (DMemDecoder の mem → DCache、Core.ibus は BusRangeSplit で bootrom 0x0000_0000 (8 KiB、rom スロット) と分岐して ICache → LineArbiter → Ddr3Ctrl)、制御レジスタが 0xA000_7000 (ext スロット)。

## 2. 制御レジスタ (`ctl`、BusIf、バイトオフセット)

| Offset | 名前 | R/W | 内容 |
|---|---|---|---|
| 0x00 | STATUS | RO | bit0: init_done (初期化完了、リフレッシュ稼働中)、bit1: cal_ok (オートキャリブレーション成功)、bit2: cal_fail (失敗、既定値で動作中) |
| 0x04 | RD_CAL | RW | [5:0] RD_SEL = 履歴中のビート 0 のスロット位置 (偶数ビート 0,2,4,6 は RD_SEL + 2b)、[11:8] RD_LAT = RD コマンドからスナップショットまでの pclk 数、[21:16] RD_SEL_ODD = ビート 1 のスロット位置 (奇数ビート 1,3,5,7 は RD_SEL_ODD + 2(b-1))。読出は実際に使われている値 (キャリブレーション結果、または書込済みならその値)。書込むとリセットまでソフトの値が優先 (3 フィールドとも書くこと) |
| 0x08 / 0x0C | DBG_DQSL | RO | 最後の読出時の DQSL 履歴 (64 スロット、bit i = スロット i、0 が最古) |
| 0x10 / 0x14 | DBG_DQSU | RO | 同 DQSU |
| 0x18 / 0x1C | DBG_DQ0 | RO | 同 DQ[0] |
| 0x20 / 0x24 | DBG_DQ8 | RO | 同 DQ[8] |
| 0x28 | RECAL | RW | bit0: 周期再キャリブレーション有効 (既定 `RECAL_ENABLE` パラメータ、TopDdr3 では 0)。2^`RECAL_REF_SHIFT` 回 (既定 65536 回 ≈ 0.5 s) のリフレッシュ毎にスクラッチラインへパターン書込 → 読出 → 走査を繰り返し、一致すれば RD_SEL / RD_SEL_ODD を更新、不一致なら現状維持。**有効にするときは最終 4 KiB を Linux から予約すること** (DT の memory size を 0x07FF_F000 に) |
| 0x2C | RECAL_COUNT | RO | 成功した再キャリブレーション回数 |
| 0x30 | RECAL_FAIL | RO | 一致が無かった回数 |
| 0x38 | WR_CAL | RW | [1:0] WR_SHIFT = 書込データの DQS に対する位置 (スロット): 1 = 中央 (設計値、既定)、0 = 1 スロット早い、2 = 1 スロット遅い。実機で書込の目を掃くための診断ノブ (`user_ddr3` が 0/1/2 で書いて読み戻す)。モデルでは 0/2 は「DQS エッジで DQ が変化」としてエラーになる |
| 0x34 | RECAL_RANGE | RO | init 以降にキャリブレーションが選んだスロットの範囲 {sel_odd_max[29:24], sel_odd_min[21:16], sel_max[13:8], sel_min[5:0]}。動いていれば目がドリフトしている証拠 |
| 0x3C | ODT | RW | bit0: ODT ピン駆動 (既定 `ENABLE_ODT`)。RTT 値は `ENABLE_ODT` のとき常に MR に入る (MR1 RTT_NOM 40Ω、MR2 RTT_WR 60Ω 動的) ので、このビットでピンを gate して MRS 再発行なしに終端を実行時 on/off できる (同一 bitstream で ODT off/on の両腕を測るため)。init 中/前はピン Low |

## 3. 読出キャリブレーション

### 3.1 オートキャリブレーション (HW、既定 ON)

`Ddr3Ctrl` は ZQCL の後、`init_done` を上げる前に自分で読出位置を決める
(`CAL_ENABLE` パラメータ、既定 1):

1. スクラッチライン (`CAL_ADDR`、既定はデバイス最終ライン 0x07FF_FFF0 =
   0x87FF_FFF0、**16 バイトが上書きされる**) に固定パターン
   (ビート b = `0x5A3C ^ {b,b,b,b}`、DQ 16 本全部がトグルする) を書く。
2. `RD_LAT = CAL_LAT_MIN` (既定 6) で読み戻し、通常の読出と同じタイミングで
   64 スロット履歴を凍結する。
3. 候補 0..49 を 1 サイクル 1 候補で走査し、**偶数ビート (0,2,4,6) と奇数
   ビート (1,3,5,7) を別々に**「候補 s をビート 0 (奇数側はビート 1) の
   位置としたとき 4 ビート 64 bit が完全一致するか」を調べ、それぞれの
   一致区間の中央を `RD_SEL` / `RD_SEL_ODD` にする (ビートは 2 スロット幅
   なので通常 2 候補が一致し、中央 = 先頭側; 奇数側は通常 RD_SEL + 2)。
   偶奇を分けるのは、fclk の立上り/立下りで取る 2 相のサンプルにデューティ
   の非対称があると奇数ビートだけ目がずれ、共通の `RD_SEL + 2b` では奇数
   ビートが直前のビートを読んでしまうため (実機 CK 121.5 MHz で観測:
   上位ハーフワードが下位ハーフワードの複製になる)。
4. 一致が無ければ `RD_LAT` を 1 増やして 2. へ (`CAL_LAT_MAX` 既定 12 まで)。
   それでも無ければ `STATUS.cal_fail` を立てて `RD_SEL_DEFAULT` /
   `RD_LAT_DEFAULT` のまま `init_done` にする (ソフトが手動で決められる)。

成功すると `STATUS.cal_ok`、`RD_CAL` に結果が読める。シミュレーションでは
モデルの `rd_delay_slots` 0..7 に対してそれぞれ RD_SEL = 42..49 / RD_LAT 9
を選ぶ (`test_ddr3`)。走査は履歴 mux → ビート抽出 → 128 bit 比較を 3 段の
レジスタで区切っている (pclk 74.25 MHz のタイミングのため)。所要時間は書込 + 読出数回 + 走査 50 サイクル程度で、
初期化の 700 µs に対して無視できる。温度ドリフトには `RECAL` (0x28) の周期再キャリブレーションで追従できる
(`test_ddr3` はモデルの読出遅延を実行中に動かして、ソフトの介入なしに
RD_SEL が追従することを確認する)。

### 実機での結果 (Tang Primer 20K、2026-09-06)

`user_ddr3` (bootrom から UART ロード) で確認済み:

* オートキャリブレーション: `STATUS` = 0x3 (cal_ok)、`RD_CAL` = 0x0C2C
  (RD_LAT 12 / RD_SEL 44)。手動掃引の一致は lat 12: sel 44-45、lat 13:
  36-37、lat 14: 28-29、lat 15: 20-21 (lat を 1 増やすと 8 スロット前進 =
  同じデータ)。DQSL 履歴にも読出バーストの `1100 1100 1100 1100` が見える。
  シミュレーション (lat 9 / sel 42) との差 3 pclk が OSER8 + IDES8 の
  往復レイテンシと配線遅延分。
* メモリテスト: アドレスパターン 16 MiB + 乱数パターン 16 MiB + バイト/
  ハーフワード書込、errors = 0。
* wrapper のフォールバック既定 (`DDR3_RD_SEL` / `DDR3_RD_LAT`) はこの実測値
  (44 / 12) にしてある。

CK を 121.5 MHz (PLL ×9) に落とす実験は逆効果だった (bulk 読出の 40% で
奇数ビートが直前ビートの値になる = デューティ非対称による奇数ビートの
位相ずれ)。148.5 MHz に戻し、偶奇別キャリブレーションで対処している。

初回の実機試験で踏んだ落とし穴 (再発防止): (1) `CAL_LAT_MIN` が 6 だと
コントローラ自身の書込バーストのエコー (IOBUF 入力は自分の駆動も見える)
が窓に入り、lat 6 / sel 5 という「RD より前」の位置で誤検出した → 現在は
窓を RD 以降に限定し cal 読出を 8 pclk 遅らせている。(2) `user_ddr3` の
掃引は D-cache に当たって 2 回目以降 DRAM を読んでいなかった → 各チェック
の前に同じ index の別ラインを読んで追い出す。

### 3.2 手動掃引 (診断用)

オートキャリブレーションが失敗する、または結果を疑うときは
`eda/cpu_riscv_ddr3/src/sw/user_ddr3.c` を bootrom からロードする:

1. STATUS と RD_CAL (自動結果) を印字してから、既知パターンを書き、
   `RD_LAT` 4..15 × `RD_SEL` 0..49 を総当りして一致した組と、各 RD_LAT での
   DQSL 履歴 (読出バーストが窓のどこに見えるか) を印字する。
   `RD_CAL` に書くとその値が優先されるので、掃引後に自動結果へ戻すには
   元の値を書き戻す (リセットまで上書きは残る)。
2. DBG_DQSL / DBG_DQSU 履歴を印字する (どこで DQS がトグルしているかが
   見える: `..0000 1100 1100 1100 1100 00..` の最初の `1` の直後がビート 0)。
3. 恒久的に固定したい場合は `TopDdr3` の `DDR3_RD_SEL` / `DDR3_RD_LAT`
   パラメータを変え、`CAL_ENABLE` を 0 にする。

書込側 (DQS と DQ の位相、tDQSS) は設計時固定で、スロット単位ではこれ以上
動かせない。うまく行かない場合は OSER8 の前段でパターンを 1 スロット
ずらす (`data_slots()` の並べ替え) か、IODELAY を DQS 出力に入れる。

## 4. シミュレーション

* `make test VERYL_TEST_ARGS="-t test_ddr3"` — コントローラ単体。モデルの
  読出遅延 0..7 スロット毎にリセットしてオートキャリブレーションの結果を
  確認、ライン / バイトマスク / ワード書込と読出、write→read 順序、
  リフレッシュを跨ぐランダムアクセス、実行中に遅延をずらして RD_CAL の
  ソフト上書きで合わせ直す手動キャリブレーション。
* `make test VERYL_TEST_ARGS="-t test_top_ddr3"` — `TopDdr3` 上で
  `test/data/ddr3_test.S` (bootrom BSRAM から実行、DDR3 への
  word/half/byte アクセス、128 MiB の端、DDR3 上にコピーしたコードの実行)。
* `sim/linux`: `make nommu DDR3=1` / `make linux DDR3=1` で `tb_linux` の
  DUT を `TopDdr3` + `ddr3_model` に切り替える (`+cosim` も同様)。
  実績 (2026-09-04、キャッシュ有効): OpenSBI + Sv32 Linux (buildroot
  ソフトフロート版) が `riscv-veryl login:` まで 19.3 億サイクル、root
  ログイン後 `uname` / `cat /proc/cpuinfo` / `free` / `ls /` まで
  24.8 億サイクル・4.9 億命令、DDR3 モデルのプロトコルエラー 0
  (Verilator で約 97 分)。オートキャリブレーション実装後 (2026-09-05) は
  `+cosim` (Spike lock-step) 付きで同じ手順を回し、ログインまで 18.0 億
  サイクル、シェル終了まで 23.6 億サイクル・4.97 億命令・49,525 トラップ
  で不一致 0 (約 109 分)。

`ddr3_model.sv` は pclk 同期で 8 スロットのベクタを直接扱う (ピンレベル波形を
1/4 CK に量子化したもの)。チェック内容: RESET#/CKE の時間、MR の値 (BL8、
CL/CWL = 6、DLL off)、ZQCL、tRCD/tRP/tRC/tRAS/tRTP/tWR/tRFC/tMRD/tMOD/
tZQinit/tXPR、リフレッシュ飢餓 (9 × tREFI)、書込時の DQS エッジ前後で DQ が
安定していること、プリアンブル/ポストアンブル、バス競合。未駆動スロットは
LFSR のゴミを返すので、サンプル点がずれれば必ず検出される。
`rd_delay_slots` 入力で読出データを 0..7 スロット遅らせられる。

## 5. FPGA (Tang Primer 20K)

```
cd eda/cpu_riscv_ddr3
make            # 合成 → build/tangprimer20k/impl/pnr/cpu_riscv_ddr3.fs
make run        # openFPGALoader --board tangprimer20k で SRAM へ
```

* クロック: 27 MHz 発振器 → CPU (27 MHz)。rPLL で 297 MHz (fclk) を作り、
  CLKDIV (÷4) で 74.25 MHz (pclk)。DDR3 CK = fclk/2 = 148.5 MHz (297 MT/s)。
* リセット: CPU 側は `reset_seq`、DDR3 側は PLL LOCK 待ち + pclk 同期。
* ピン: `src/tangprimer20k/pins.cst` (Sipeed の DDR3 サンプルと同じ割当、
  SSTL15 / SSTL15D、VREF=INTERNAL)。
* microSD (SPI モード): SOM の SDIO_CLK N10 / CMD R14 (MOSI) / D0 M8 (MISO) / D3 N11 (CS#) を `SpiMaster` に接続 (0xA000_3000、doc/sd_boot.md)。
* bootrom は Nano 9K 版と同じ `eda/cpu_riscv_veryl/src/sw/bootrom*.hex`
  (BSRAM 8 KiB、UART ローダ)。

## 6. 実機での既知の制約: DDR3 スイッチングノイズ

Tang Primer 20K 実機で確認 (2026-09-06): **DDR3 の高速 I/O スイッチング
(148.5 MHz CK、297 MT/s の DQ/DQS) が電源/GND プレーン経由でノイズを出し、
それと時間的に重なった他の I/O やマージンの狭い信号を稀に乱す**。論理では
なく物理 (電源/SI) の問題で、シミュレーションと Spike lock-step では一切
出ない。切り分けの経緯:

* 症状 A: `user_ddr3` が数値を印字した直後に掃引 (大量 DDR3 アクセス) を
  始めると、UART TX FIFO の排出中のバイトが 0x00 に化ける。UART は水晶
  直結 (PLL 非経由) なのに壊れる。CPU クロックを 13.5 MHz に落としても、
  474138a / 595e106 どちらの bitstream でも再現 → タイミング・PLL・配置・
  クロック非依存。`putc_` に各バイト後の TEMT 待ち (完全排出) を入れて印字と
  DDR3 を時間分離すると完全に消える (現在の `user_ddr3` はこの排出入り)。
* 症状 B: Linux が起動後 ~44 s で稀に SIGSEGV (ポインタ破損)。DDR3 実行中の
  低頻度なビット化けで、同根と見られる。
アイ幅について (重要な訂正): slot = CK/4 = 1.684 ns = **ちょうど UI/2** (UI =
CK/2 = 3.367 ns @ 148.5 MHz)。したがって:
* **書込アイは測れていない**。`user_ddr3` の WR_SHIFT 3 点掃引 (0/1/2) は DQ を
  ±1 slot = ±UI/2 ずらすので、0/2 は DQS ストローブを DQ の遷移点に乗せる =
  正常な DDR3 でも構造的に必ず失敗する。`0=255 / 2=253` は「アイが狭い」証拠
  ではなく常に出る値で、書込マージンの幅を一度も解像していない。
* **読出アイは健全**。RD_SEL は slot 粒度で、"run of 2" = 2 slot = 3.367 ns =
  ちょうど 1 UI = slot サンプリングで示せる最大の合格範囲。狭さの証拠ではなく
  フル幅アイの証拠。
つまり**読み書きどちらのアイも狭いという証拠は無い**。間欠エラーはマージン
不足ではなく、DDR3 スイッチングノイズの過渡的な結合イベント (UART 化けで独立
に実証) である。実測で確認済み: CK を 121.5 MHz に下げても (bitstream provenance
確認済み)、DRAM ODT (MR1 RTT_NOM 40Ω + MR2 RTT_WR 60Ω) を on にしても、write
eye/read run/Segfault 率は不変 — マージンを動かす lever がノイズに効かないのは
「直すべきマージン問題が無い」ため。

対策方向: CK 低減・ODT・IODELAY はいずれも「既にフル幅のアイ内でサンプル点を
動かす」だけで過渡ノイズへの耐性 (マージン) を作れないので **RTL では届かない**。
本当に効くのは**基板/電源の SI** (デカップリング増強、DDR3 配線短縮、VREF/GND
プレーン) = ボード側の領域。ソフト緩和として、UART など重要出力を DDR3 アクセス
と時間分離する (`user_ddr3` の putc_ は各バイト後に TEMT 待ち)。プロジェクト目標
「実機で Linux がシェルまで」は達成済みで、残差は init 集中期の間欠 crash
(~5-7 / 3 ブート) = 既知の基板 SI 限界。ODT (0x28 RECAL の隣、0x3C ODT bit0、
既定 on) と WR_SHIFT (0x38) は無害で残置。診断用に IODELAY 掃引で UI 内のアイ
幅を実測する余地はあるが、修正にはならない。

### 6.x 書込アイの実測 (IODELAY 掃引、2026-09-06)

上記「測れていない」を解消するため、DQS 出力に GW2A IODELAY を挿入して
(`WR_IODLY` レジスタ 0x40、25 ps/tap 公称・0..127 tap、bit31=busy)、DQS を
DQ に対して細粒度で歩かせながら memtest を回す診断ビットストリームを作成
(commit 4c68dba/6ae4fa1、tag `cpu_riscv_ddr3_wriodly_6ae4fa1.fs`)。IODELAY 2 個 +
制御ネットの輻輳で PR0004 を踏むため、この診断ビルドのみ ICACHE 4 KiB
(通常は 8 KiB)。掃引は DQ を WR_SHIFT で ±UI/2 プリシフトし、DQS tap を 0..127
掃いて errors=0 の連続範囲を測る。**二点掃引 (WR_SHIFT=1 と =2) の自己較正**が肝:
WR_SHIFT ステップは構造上ちょうど UI/2 = 1684 ps なので、両掃引の late エッジの
tap 差がそのステップを tap 単位で与える = **in-situ で ps/tap が確定**する
(データシート 25 ps 仮定が不要)。

実機結果 (Tang Primer 20K):
* rig 健全性: rb==tap 128/128、busy timeout 0、mismatch 0。
* WR_SHIFT=2: pass tap 0..102、late エッジ ~102 (early は tap 0 から pass = truncated)。
* WR_SHIFT=1 (運用点): pass tap 0..45、late エッジ 45/46 でクリーン・急峻 (~3 tap ≈ 90 ps)。
* **自己較正**: late エッジ差 Δ = 102.5 − 45.5 = **57 tap** → ps/tap = 1684/57 ≈
  **29.5 ps** (エッジ onset 基準、s2 の軟らかい late を 50% 交差で取ると ~26.5、
  正直には **26〜30 ps/tap**。実シリコンは公称 25 より大きい)。
* **較正済みの結論**:
  - 書込アイ幅 ≥ 103 tap = **2.7〜3.0 ns = ≥ 80〜90% UI** (early 到達不能のため下限。
    物理上限 ≈ UI − tDS − tDH ≈ 3.2 ns なので真値は概ね [2.7, 3.2] ns にブラケット)。
  - 運用点 (WR_SHIFT=1) の late マージン = 45.5 tap = **1.2〜1.34 ns** (直接実測)。
    量産 (IODELAY 無し) image へは base 遅延 (~0.2〜0.3 ns、推定) を足し戻して ≈ 1.5〜1.6 ns。
  - IODELAY の tap-0 固有遅延は較正後 **小さい** (~0.2〜0.3 ns) と判明。当初の
    「~0.8 ns」は 25 ps/tap 仮定の産物で撤回。設計点は真中心より ~0.25 ns late、
    early マージン ~1.8 ns。
* **early エッジは原理的に到達不能**: DQS への IODELAY は遅延の**加算**のみ、
  WR_SHIFT は slot (UI/2) 粒度でそれ未満のプリシフトを作れず、WR_SHIFT=3 は RTL で
  1 にクランプ (`ddr3_ctrl.veryl:377`)、かつ +1 UI は BL8 ワードを 1 ビート回転させて
  全 tap mismatch になる。early を測るには DQS base の負方向短縮 (不可) か DQ 側の
  sub-UI 遅延 (16 IODELAY → 輻輳) が要る。よって幅は下限値のまま。

**総括**: 較正後も両マージン > 1.2 ns、アイはほぼフル UI。「間欠不具合はマージン
不足ではなく基板 SI ノイズ」という結論を実測で最も強く裏づけた。診断で分かった
未解決の観察: s2 の late エッジ (~20 tap 遷移) が s1 (~3 tap) より遥かに軟らかい —
+UI/2 プリシフト時のみ late 側の遷移が広い理由 (DQ スルーレート? 偶奇ビート skew?)
は将来の SI 調査の手がかり。IODELAY RTL は診断専用 (量産は WR_SHIFT=1 固定・
IODELAY 無しで ICACHE 8 KiB)。

## 7. 今後

* オープンページ / バンク並列化 (現状は毎回 ACT → RD/WR(AP))。
* IODELAY による UI 内のアイ幅の実測 / 中央合わせ (診断用。上記のとおり
  過渡ノイズには効かないが、書込アイ幅を初めて測るには IODELAY が要る)。
* DLL-on (CK ≥ 300 MHz) への引き上げ。

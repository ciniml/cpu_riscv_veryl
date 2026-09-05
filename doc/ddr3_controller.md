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
| 読出 | CL = 6 CK + tDQSCK + 配線遅延の後にデータ。DQS は使わず、全スロットでサンプルした DQ の 64 スロット履歴から `RD_SEL + 2b` 番目を拾う (下記キャリブレーション) |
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
| 0x00 | STATUS | RO | bit0: init_done (初期化完了、リフレッシュ稼働中) |
| 0x04 | RD_CAL | RW | [5:0] RD_SEL = 履歴中のビート 0 のスロット位置、[11:8] RD_LAT = RD コマンドからスナップショットまでの pclk 数 |
| 0x08 / 0x0C | DBG_DQSL | RO | 最後の読出時の DQSL 履歴 (64 スロット、bit i = スロット i、0 が最古) |
| 0x10 / 0x14 | DBG_DQSU | RO | 同 DQSU |
| 0x18 / 0x1C | DBG_DQ0 | RO | 同 DQ[0] |
| 0x20 / 0x24 | DBG_DQ8 | RO | 同 DQ[8] |

既定値: シミュレーション (モデルはサンプルを 1 pclk 遅れで返す) では RD_LAT = 8、
RD_SEL = 43 で、ビート 0 (スロット 42-43) の中央を拾う。実機は IDES8 の
レイテンシと配線遅延の分だけずれるので下記の手順で決める。

## 3. 読出キャリブレーション手順 (実機)

読出はスロット (1/4 CK ≈ 1.68 ns) 単位の固定サンプル点なので、ボード毎に
一度 `RD_SEL` を決める (温度・電圧で数百 ps 動くので、目のほぼ中央を選ぶ)。

1. bootrom から `eda/cpu_riscv_ddr3/src/sw/user_ddr3.c` (メモリテスト +
   スイープ) をロードする。プログラムは STATUS.init_done を待ってから
   * 既知パターンを DDR3 に書く
   * `RD_LAT` を 6..10、`RD_SEL` を 0..63 で振りながら読み戻し、一致した
     (lat, sel) の組を UART に印字する
   * DBG_DQSL / DBG_DQSU 履歴を印字する (どこで DQS がトグルしているかが
     見える: `..0000 1100 1100 1100 1100 00..` の最初の `1` の直後がビート 0)
2. 一致する `RD_SEL` の連続区間の中央を採用する。ビートは 2 スロット幅なので
   区間長は通常 1-2。区間が見つからなければ `RD_LAT` を変える (履歴は 8 pclk 分
   しかない)。
3. 決めた値を `TopDdr3` の `DDR3_RD_SEL` / `DDR3_RD_LAT` パラメータ
   (FPGA ラッパー `eda/cpu_riscv_ddr3/src/tangprimer20k/top.sv`) に書き込む。
   ソフトから起動時に書き直してもよい。

書込側 (DQS と DQ の位相、tDQSS) は設計時固定で、スロット単位ではこれ以上
動かせない。うまく行かない場合は OSER8 の前段でパターンを 1 スロット
ずらす (`data_slots()` の並べ替え) か、IODELAY を DQS 出力に入れる。

## 4. シミュレーション

* `make test VERYL_TEST_ARGS="-t test_ddr3"` — コントローラ単体。init、
  ライン / バイトマスク / ワード書込と読出、write→read 順序、リフレッシュを
  跨ぐランダムアクセス、モデルの読出遅延を 3 スロットずらして RD_SEL で
  合わせ直すキャリブレーション。
* `make test VERYL_TEST_ARGS="-t test_top_ddr3"` — `TopDdr3` 上で
  `test/data/ddr3_test.S` (bootrom BSRAM から実行、DDR3 への
  word/half/byte アクセス、128 MiB の端、DDR3 上にコピーしたコードの実行)。
* `sim/linux`: `make nommu DDR3=1` / `make linux DDR3=1` で `tb_linux` の
  DUT を `TopDdr3` + `ddr3_model` に切り替える (`+cosim` も同様)。
  実績 (2026-09-04、キャッシュ有効): OpenSBI + Sv32 Linux (buildroot
  ソフトフロート版) が `riscv-veryl login:` まで 19.3 億サイクル、root
  ログイン後 `uname` / `cat /proc/cpuinfo` / `free` / `ls /` まで
  24.8 億サイクル・4.9 億命令、DDR3 モデルのプロトコルエラー 0
  (Verilator で約 97 分)。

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

## 6. 今後

* オープンページ / バンク並列化 (現状は毎回 ACT → RD/WR(AP))。
* DQS 履歴からの自動キャリブレーション (DBG_DQS の最初の立上り + 1 を
  RD_SEL にする)、IODELAY による微調整。
* DLL-on (CK ≥ 300 MHz) への引き上げ。

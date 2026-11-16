# riscv-veryl

Veryl による RISC-V **RV32IC** CPU コアの実装 (RV32I + Zicsr + C 圧縮命令拡張)。
元実装: `../seccamp_riscv_cpu` (Chisel)

## プロジェクト構成

```
src/                       Veryl ソースファイル
target/                    veryl build の生成物 (SystemVerilog) — git 管理外
external/                  外部 Veryl パッケージ (path 依存) — 例: dvi_out
doc/                       設計ドキュメント・ポーティング方針
eda/cpu_riscv_veryl/       Tang Nano 9K (Pmod) 向け Gowin 合成プロジェクト
eda/cpu_riscv_ddr3/        Tang Primer 20K (DDR3) 向け Gowin 合成プロジェクト (TopDdr3)
eda/trace_viewer_25k/      Tang Primer 25K の CPU トレースビューア (TopViewer、doc/cpu_trace.md 段階 4)
sim/ddr3/                  Verilator 用 DDR3 振る舞いモデル (ddr3_model.sv)
eda/targets/<board>/       ボード固有 Make 設定 + Pmod ポートマップ
eda/mod/<module>/          Pmod モジュール毎のピン定義 CSV (HUB75 等)
eda/local.mk               (gitignored) ローカル環境向けの上書き — GW_SH 等
eda/local.mk.example       上記のテンプレート
tools/mappmod/             Pmod ピン自動割当ツール (fpga_samples 由来の Rust 実装)
sim/linux/                 Verilator で Top 上に Linux を起動するハーネス (doc/linux_sim.md)
```

## ツールチェーン

- **Veryl** 0.20+ — `veryl build` で SystemVerilog を生成
- **verilator** — シミュレーション
- **Gowin GowinSynthesis 1.9.11.03_edu** — Tang Nano 9K (GW1NR-9C) 合成
- パスが通っている: `~/.cargo/bin/veryl`

## よく使うコマンド (Makefile 経由を推奨)

リポジトリルートで:

```sh
make fmt            # フォーマット
make check          # 型・構文チェック
make build          # SV 生成 (target/ へ出力)
make test           # テスト実行
make verify         # check + build + test を一括実行
make riscv-tests-test  # riscv-tests rv32ui-p-* を全実行
make kanata TEST=add   # 単一テストを Kanata パイプライントレース付きで実行
make cosim TEST=rv32mi-p-scall  # Spike とコミットトレースを突き合わせ
make cosim-all                  # 全 riscv-tests で同上
(cd sim/linux && make nommu)    # Verilator 上で nommu Linux を起動 (doc/linux_sim.md)
(cd sim/linux && make linux BR_OUT=~/work/rv32linux_sf)  # OpenSBI + Sv32 Linux を起動
(cd sim/linux && make linux DDR3=1 COSIM=1 BR_OUT=...)   # TopDdr3 + DDR3 モデルで同上 (+Spike lock-step)
(cd sim/linux && make linux-eth DDR3=1 BR_OUT=...)       # 同上 + Linux の Ethernet ドライバで tb ホストへ ping
(cd sim/periph && make linux-eth BR_OUT=...)           # 同じ試験を Spike (CPU) + RTL 周辺で 82 s (doc/spike_periph_sim.md)
tools/ethload enx00e5f13ae768 sim/linux/sd.img          # Primer 20K へ Ethernet でブートイメージ転送 (doc/ethernet.md)
tools/ethboot_repeat.sh IFACE IMAGE N                   # 繰り返し Ethernet ブート + クラッシュ集計
```

FPGA 合成 (Tang Nano 9K Pmod):

```sh
cd eda/cpu_riscv_veryl
make            # 合成 (build/tangnano9k_pmod/impl/pnr/cpu_riscv_veryl.fs)
make rebuild    # クリーンしてから再合成
make run        # bitstream を SRAM へ書き込み
make deploy     # bitstream を Flash へ書き込み
```

ローカル環境固有の値 (`RISCV` ツールチェーンパス、`VERYL` バイナリ、
`RT` riscv-tests のソースパス、`GW_SH` Gowin shell、`OPENFPGA_LOADER`、
`PROGRAMMER_CABLE` 等) はプロジェクトルートの `local.mk` に集約する
(gitignored)。テンプレートは `local.mk.example` を参照。

書式は `KEY=value` (Make の `:=` ではなく) で、絶対パスのみ使用すること
— このファイルは `make` (`-include local.mk`) と `tools/*.sh`
(`. ./local.mk`) の両方から読まれる。

旧 `eda/local.mk` も後方互換性のため引き続き読込まれるが、新規設定は
ルートの `local.mk` にまとめる方を推奨。

## ポーティング対象

`../seccamp_riscv_cpu` の Chisel 実装 (RV32I 5段パイプライン) を Veryl に移植する。
現状の主要コンポーネント:

- `Core` — 5段パイプライン RV32IC + Zicsr、M/U モード (`src/core.veryl`)。IF 段で
  `CDecoder` が 16-bit 圧縮命令を 32-bit 等価に展開し、その後の ID/EX/MEM/WB
  は既存の RV32I パイプラインを流用。32-bit 命令が word 境界をまたぐ
  (PC[1]=1 ケース) は IF 内の 2 サイクル straddle FSM で吸収。
  **トラップは精密**: 例外要因は各段で `{exc, cause, tval}` として命令に
  付随して流れ (IF: 不正 C 命令 / ID: 不正命令・ECALL・EBREAK・U-mode の
  MRET・割込の付与 / EX: ミスアライン load/store / MEM: 不正 CSR アクセス)、
  **MEM 段を唯一のコミット点**として、そこでトラップ・MRET を確定し
  IF/ID/EX をフラッシュして PC を mtvec / mepc に向ける。SFENCE.VMA と
  satp 書込、FENCE.I のコミットも同様に IF/ID/EX をフラッシュして次命令を
  再フェッチする (後続命令が旧変換 / 旧キャッシュ内容でフェッチ済みに
  なるのを防ぐ、Spike と同じ挙動)。割込は ID 段の
  実命令に付与され、その命令は実行されず mepc になる。WFI と FENCE/FENCE.I
  は NOP。ミスアライン load/store は HW 未対応 (トラップ → SW でエミュ)。
- **M 拡張 / A 拡張** (`Core` の `ENABLE_M` / `ENABLE_A` パラメータ、既定 1):
  MUL/MULH/MULHSU/MULHU は EX 段の 33×33 符号付き乗算器で 1 サイクル、
  DIV/DIVU/REM/REMU は EX 段の 32 サイクル逐次除算器 (`exe_busy` で IF/ID/EX を
  保持し MEM にバブルを流す。トラップでフラッシュされれば中断)。
  LR.W/SC.W/AMO*.W は MEM 段で処理: LR = ロード + 予約、SC = 予約一致時のみ
  ストア (rd = 0/1)、AMO = 読出フェーズ → 演算 → 書込フェーズの 2 相
  (`mem_amo_phase`)。単一ハートなので予約は {valid, addr} のみ。misa の M/A
  ビットはパラメータに追従。**Tang Nano 9K ラッパー
  (`eda/cpu_riscv_veryl/src/tangnano9k_pmod/top.sv`) は両方 0** (収まらない)。
- **S-mode** (`ENABLE_S`、既定 1): sstatus/sie/sip (mstatus/mie/mip の
  mideleg マスク付きビュー)、stvec、scounteren、sscratch、sepc、scause、
  stval、satp (MODE+PPN、ASID は 0 固定)、medeleg (bit 11 と予約ビット以外)、
  mideleg (SSIP/STIP/SEIP)。トラップは M 未満のモードで medeleg/mideleg が
  立っていれば S へ委譲 (sepc/scause/stval、SPP/SPIE/SIE)、それ以外は M。
  割込は「M レベル (非委譲) は M 未満または MIE、S レベル (委譲) は U または
  S かつ SIE」で判定し M > S、外部 > ソフト > タイマの優先。SRET (S では
  TSR=0 のとき可)、WFI (S では TW=0 のとき可、U は不可、NOP)、SFENCE.VMA
  (S では TVM=0 のとき可、MMU が来るまで NOP)、satp は S かつ TVM=1 で不正
  命令。MRET/SRET で M 未満に降りるとき MPRV をクリア。ECALL の cause は
  8/9/11。Nano 9K ラッパーは `ENABLE_S=0`。
- `Mmu` — Sv32 MMU (`src/mmu.veryl`)。Core 内部で FetchUnit / MEM 段の
  仮想アドレスバス (`vibus`/`vdbus`) と外部の物理バス (`ibus`/`dbus`) の間に
  入る。ITLB / DTLB 各 4 エントリ全連想 (ラウンドロビン)、共有 PTW は
  `dbus` を借りて PTE を読む (データアクセス優先)。変換は satp.MODE=1 かつ
  実効特権 < M のとき (データは MPRV なら MPP)。**A/D ビットは HW で更新せず
  ページフォルト** (Svade、Linux と Spike 既定に一致)。TLB ヒットでも権限 /
  A/D で不可なら再ウォークしてから判定するので、ソフトが PTE を直した後は
  SFENCE.VMA なしでも通る。SFENCE.VMA と satp 書込のコミットで全消去。
  命令側フォルトは FetchUnit に `fault` フラグ付き応答として渡り ID 段で
  cause 12 (tval = フォルトした語のアドレス)、データ側は `o_d_fault`
  パルスで MEM 段が cause 13/15 (tval = VA)。megapage の PPN[0]≠0、
  W&!R、非リーフの A/D/U、レベル 0 の非リーフもフォルト。物理アドレスは
  下位 32 bit のみ。検証: rv32si-p-dirty と `test/data/mmu_test.S`
  (`test_mmu`: 2 段テーブル、非恒等写像、RO/未マップ/SUM/A=0/X-only/非 X)。
- `CsrUnit` — CSR ファイルと特権状態 (`src/csr_unit.veryl`)。mip の
  CSRRS/CSRRC は SEIP についてソフト側ビットだけを RMW する (PLIC の
  ハード SEIP を書き戻すと固定されて割込ストームになる — Linux 起動で
  実際に踏んだ)。
  mstatus (MIE/MPIE/MPP=M|U)、misa (RV32IC+U、RO)、mie/mip (M ビットのみ)、
  mtvec (direct/vectored)、mcounteren、mscratch、mepc、mcause、mtval、
  mcycle(h)/minstret(h)、cycle/time/instret(h) (RO ビュー、U-mode は
  mcounteren でゲート)、mvendorid/marchid/mimpid/mhartid (=0)、
  tselect/tdata1-3 (0 固定、書込無視)。旧 custom GPIO CSR (0x7C0) は廃止
  (未使用、Gpio モジュールが実体)。例外 cause はパイプライン内では
  `{intr, code[4:0]}` の 6 bit、mtval はコミット点で cause から導出
  (不正命令 → 生エンコーディング、EBREAK → PC、ミスアライン → アドレス)。
  未実装 CSR、RO CSR への書込、権限不足は `o_illegal` → 不正命令トラップ
  (pmp*/satp/medeleg 等はこれで「存在しない」と検出される)。`time` は
  `i_mtime` (現状 SysInfo の 64 bit カウンタ、将来 CLINT の mtime)。
- `CDecoder` — 16-bit 圧縮命令の展開器 (`src/c_decoder.veryl`)。pure
  combinational、illegal C 命令は BUBBLE 相当を返す。
- `BusIf` — システムバスの Veryl `interface` (`src/bus_if.veryl`)。valid/ready
  のリクエストハンドシェイク + 読出応答 `rvalid`/`rdata` の単純バス
  (1 マスタあたり outstanding 1、書込はハンドシェイクで完了 = posted)。
  Core / Memory / 全ペリフェラルはこの `modport master` / `slave` で接続する。
  プロトコルの詳細はファイル先頭コメントを参照。
- `FetchUnit` — Core の IF 段 (アドレス提示 → `valid` 付きで語が返る方式) を
  `BusIf` マスタに変換するアダプタ (`src/fetch_unit.veryl`)。直近 1 語の
  バッファを持ち、同一語内の C 命令ペア / straddle 2 サイクル目を再フェッチ
  なしで供給する。データバスの書込アドレスと一致するバッファは無効化される。
- `Memory` — 4 バイトレーン構成のデュアルポートメモリ (`src/memory.veryl`)。
  `ibus` (読出専用) / `dbus` の 2 つの `BusIf` スレーブポートを持ち、常時
  ready、読出はハンドシェイクの翌サイクルに `rvalid`。
- `DMemDecoder` — Memory / GPIO / UART / SysInfo / TextConsole / Hub75 を切り分けるバスデコーダ (`src/dmem_decoder.veryl`)。
  ヒットしたターゲットにのみ `valid` を転送し、読出はハンドシェイク時に
  ターゲットを記憶して応答を戻す。未マップ領域は即 ready + 翌サイクル
  `0xDEAD_BEEF`。
- `BusWaitInserter` — 検証用のウェイトステート挿入器 (`src/bus_wait_inserter.veryl`)。
  LFSR で ready の抑止と読出応答の遅延 (0..3 サイクル追加) を入れる。
  `SimTop`/`RiscvTestHarness` の `BUS_WAIT` パラメータ (≠0 でシード) で
  命令/データ両バスに挿入され、riscv-tests は各テストが通常版と
  `_slowbus` 版の 2 回走る (`tools/gen_tb_riscv_isa.py`)。
- テスト構成: riscv-tests は rv32ui 全部 + rv32mi (shamt 以外全部: illegal /
  ma_fetch / mcsr / sbreak / ma_addr / *-misaligned / csr / breakpoint /
  scall) + rv32uc + rv32um (8) + rv32ua (10) + rv32si (csr / dirty /
  ma_fetch / sbreak / scall / wfi)。Spike 突き合わせは
  `--priv=msu`。`p` 環境は `mret` で MPP のモードへ落ちるので **rv32ui
  テストは U-mode で走る**。riscv-tests が触らない非同期割込・mstatus
  スタック・U-mode トラップは `test/data/irq_test.S` + `test_irq`
  (`src/tb_core.veryl`) の指向テストで検証 (メールボックス 0x8000_1000 で
  ベンチが `i_meip` を上げ下げ、0x8000_1004 に結果コード)。
  `CORE_TRACE` を define するとリタイア毎のレジスタ書込に加えて
  `[CORE] TRAP pc= cause= tval= …` / `[CORE] MRET` 行が出る。
- **ISS 突き合わせ** (`doc/iss_cosim.md`): `COMMIT_TRACE` を define すると
  Core が Spike `--log-commits` 互換のコミットログ
  (`core   0: <priv> 0x<pc> (0x<insn>) x<rd> 0x<val> mem 0x<addr> [0x<data>]`、
  トラップは `... trap 0x<cause> 0x<tval>`) を出す。`tools/run_cosim.sh`
  が Spike (`~/opt/spike`、`local.mk` の `SPIKE`) と RTL の両方を走らせ、
  `tools/cosim_compare.py` が pc / 命令 / 特権 / rd / メモリアクセスを命令
  単位で比較する (CSR 書込値はデフォルト比較外、カウンタ CSR 読出の rd も
  無視)。`make riscv-tests-build` は ELF を残すようになった。Spike 側の
  ブート ROM (0x1000) は RTL 先頭 PC で同期して読み飛ばし、tohost 書込後の
  スピンループ分の余剰は無視される。
- **Spike lock-step** (`sim/linux/cosim.cpp`, `doc/linux_sim.md`): Linux
  ハーネス `sim/linux/tb_linux.sv` に `+cosim` を付けると Spike を同一
  プロセスで 1 命令ずつ step させ、retire / トラップ毎に pc・特権・rd・
  メモリアクセス・トラップ内容を比較する (`make linux COSIM=1`)。割込は RTL
  駆動 (Spike の mip を backdoor で操作)、実装依存 CSR と MMIO ロードは RTL
  値で Spike の rd を上書き。Spike が無条件に持つ CSR (mstatush, medelegh,
  menvcfg(h), senvcfg, mcountinhibit, mhpm*/hpm*, tinfo, mcontext,
  mconfigptr) は RTL 側も RO 0 / 保持のみで実装済み。
- **DDR3 コントローラ / TopDdr3** (`doc/ddr3_controller.md`): Tang Primer 20K
  の SOM 上 DDR3 (1 Gbit x16 = 128 MiB) を Gowin の暗号化 IP を使わず
  GW2A の IOLOGIC プリミティブ (OSER8 / IDES8 / IOBUF) で駆動する自作
  コントローラ。`Ddr3Ctrl` (`src/ddr3_ctrl.veryl`) は `LineBusIf::slave`
  + 制御レジスタ (`BusIf`、DMemDecoder の `ext` スロット 0xA000_7000) +
  CDC を内包、DLL-off / BL8 / クローズドページ、CK = 148.5 MHz
  (297 MT/s)、部分書込は DM。`Ddr3PhyGw2a` (`src/ddr3_phy_gw2a.veryl`)
  は Gowin 合成専用、Verilator では `src/gowin_sim_models.veryl` の簡易
  モデルで elaborate する (合成には入れない)。`TopDdr3`
  (`src/top_ddr3.veryl`) = Core + I/D キャッシュ + LineArbiter + bootrom
  BSRAM (0x0000_0000、8 KiB、`BusRangeSplit` で ibus を分岐、データ側は
  DMemDecoder の `rom` スロット) + DDR3 (0x8000_0000、128 MiB) + 周辺。
  検証: `test_ddr3` / `test_top_ddr3` / `test_top_ddr3_sdboot`
  (`src/tb_ddr3.veryl`)、`sim/linux` の `make linux DDR3=1` (OpenSBI +
  Sv32 Linux がシェルまで、Spike lock-step で 4.6 億命令不一致なし、
  2026-09-05)。合成は `eda/cpu_riscv_ddr3` (Logic 61% / CLS 85% /
  BSRAM 18/46、Fmax CPU 31.1 MHz / pclk 96.5 MHz、bitstream 生成済み)。
  **Primer 20K ラッパーは `ICACHE_PREFETCH=0`**: prefetch ON だと
  67% / CLS 85% で配線が通らない (PR0004、DDR3 IOLOGIC 混雑との複合)。
  読出抽出は 3 段パイプライン化して pclk のタイミングを確保。
  **Primer 20K 実機で DDR3 動作確認済み (2026-09-06)**: auto-cal が
  cal_ok で RD_LAT 12 / RD_SEL 44 (RD_CAL=0x0C2C) を自動選択、16 MiB の
  アドレス + ランダムパターン memtest が errors 0 PASS。踏んだ落とし穴 2 つ
  (キャリブレーションが書込エコーを誤検出 → CAL_LAT_MIN=8 + 読出ギャップ、
  掃引診断が D-cache ヒットで古い値を読む → 追い出し) は doc に記録。
  wrapper のフォールバック既定も実測値 44/12 (auto-cal 失敗時のみ使用)。
  **2026-11-17: DQ 入力 IODELAY + bootrom の目の中央合わせ** (`ddr3_dlycal.h`、
  DQ_DLY / CAL_CMD レジスタ): スロット単位の選択では奇数ビートがマージン 0 で、
  トレース送信ノイズで命令語が化け Linux が落ちた (doc/cpu_trace.md §6)。
  再キャリブレーションは使用中スロットが通る間は維持 (doc/ddr3_controller.md §3.2)。
- **キャッシュ** (`doc/cache.md`): `ICache` (8 KiB, read-only) / `DCache`
  (4 KiB, write-through, no-write-allocate)、いずれも direct-mapped 16 B
  ライン。`Core.ibus` と `DMemDecoder` の mem ターゲットの後ろに入り、
  next-line 先読み付き (`ICACHE_PREFETCH`、既定 ON)。`LineArbiter` (D 優先)
  で 128 bit の `LineBusIf` 1 本にまとめて
  `LineToBusBridge` (32 bit × 4 ビート) 経由で `Memory` へ。DDR3
  コントローラは `LineBusIf::slave` を直接実装する。FENCE.I は
  `Core.o_fence_i` で I-cache を一括無効化 + パイプラインフラッシュ。
  `Top.ENABLE_CACHE` (既定 1、Nano 9K は 0)、`MEM_DELAY` (sim 用固定
  レイテンシ)。riscv-tests は `SimTop.ENABLE_CACHE=1` でキャッシュ込み。
- `SpiMaster` — メモリマップ SPI マスタ (`src/spi_master.veryl`、mode 0、
  8 bit 転送、DATA/CTRL(CS_N+CLKDIV)/STATUS(BUSY))。SD カードを SPI モードで
  読むための最小実装で、microSD から DDR3 に Linux イメージを流し込む
  bootrom ローダ (`eda/cpu_riscv_veryl/src/sw/sdcard.h`: `sd_init` /
  `sd_read_block` / `sd_load_image` 単一セグメント / `sd_boot_load`
  マルチセグメント) が使う。**SD ブート bootrom**
  (`eda/cpu_riscv_ddr3/src/sw/bootrom_ddr3.c`) は DDR3 初期化待ち → SD の
  スーパブロック ('RVSD'、`tools/mksdimage.py` で生成) から OpenSBI +
  DTB を DDR3 へ流し込み → `a0=0, a1=dtb` でジャンプ、失敗時は UART
  ローダにフォールバック。Primer 20K ラッパーは `bootrom_ddr3_*.hex` を
  BSRAM に初期化。**2026-09-06 実機達成**: Primer 20K で microSD →
  自作 DDR3 → OpenSBI → Sv32 Linux 起動 (シェルまで)。SDSC は
  byte-addressed (CMD58 OCR で判定、`block<<9`+CMD16)。SD イメージは
  `sim/linux` の `make sdimage BR_OUT=...` で生成 (doc/sd_boot.md)。
  Verilator 用 SD カードモデルは `sim/sd/sd_spi_model.sv`、
  検証は `test_spi` (SPI 単体) と `test_top_ddr3_sdboot` (実 bootrom の
  SD→DDR3→ジャンプ→DDR3 実行のエンドツーエンド) (`doc/sd_boot.md`)。Top /
  TopDdr3 が `o_spi_*` / `i_spi_miso` を公開 (Nano 9K ラッパーは tie-off、
  Primer 20K は SOM の microSD に結線済み)。
- `EthMac` — RMII 100 Mbps Ethernet MAC、PIO + store-and-forward パケット
  FIFO (`src/eth_mac.veryl`、`src/pkt_fifo.veryl`、`src/crc32.veryl`、
  `doc/ethernet.md`)。TopDdr3 のみ (0xA000_9000、PLIC ソース 2)、Primer 20K
  Dock の RTL8201F (RMII、PHY の 50 MHz を入力)。TX 2 KiB / RX 8 KiB、
  宛先 MAC フィルタ (MAC_LO/HI、リセット時は promiscuous)、MDIO ビットバン、
  TX 完了 / RX 到着割込。GW2A では `case` 選択のバイトレジスタが誤合成された
  実績があり、TX エンジンはシフトレジスタ構成 (`TX_TRACE=1` でオンチップ
  トレース)。ベアメタル: `eda/cpu_riscv_veryl/src/sw/eth.h`、`user_ethecho` /
  `user_ethload` (UART ウィンドウから Ethernet ブートローダ、raw EtherType
  0x88B5 または UDP/IPv4 ポート 7331 (固定 IP `ETHLOAD_IP` 既定
  192.168.37.2 + ブロードキャスト受付、`tools/ethload.py --udp`、特権不要、
  LAN 越し 16 MB 7 s) / `user_ethlb` (PHY ループバック自己テスト)、ホスト
  `tools/ethtest.py` / `tools/ethload.py` (`tools/eth-python-setup.sh` で
  CAP_NET_RAW 付き python を用意すれば sudo 不要)。**Linux ドライバ**
  `sim/linux/drivers/rveth/rveth.c` (NAPI、mdio-bitbang + phylib、
  `tools/kernel_add_rveth.sh <kdir>` でカーネルツリーへ導入、DT は
  `compatible = "riscv-veryl,eth-mac"`)。Verilator では `sim/eth/rmii_host_model.sv`
  (ARP/ICMP 応答ホスト + MDIO PHY モデル) を相手に `make linux-eth DDR3=1`。
  Primer 20K の合成は `-route_option 1` が必要 (既定ルータは PR0004 で失敗)。
- **Spike 併用シミュレーション** (`sim/periph/`、`doc/spike_periph_sim.md`):
  `SimPeriph` (`src/sim_periph.veryl` = DMemDecoder + UART/CLINT/PLIC/EthMac/
  GPIO/SysInfo、他は BusStub) を Verilator `--cc` で回し、CPU と DRAM は
  Spike `processor_t` (`main.cpp` の `simif_t`、MMIO → バストランザクション、
  割込線 → mip backdoor、mtime → time CSR)。Linux + ドライバ試験が 75 分 →
  82 s。周辺とドライバの検証用で、Core/MMU/キャッシュ/DDR3 はフル RTL で。
- `Gpio` — メモリマップ 32 ビット出力 (`src/gpio.veryl`)
- `UartTx` / `UartRx` / `Uart` — 8N1 UART + 16 段 TX/RX FIFO、**16550 互換
  レジスタ** (`src/uart_*.veryl`)。Linux の 8250 ドライバ (`ns16550a`,
  reg-shift=0, reg-io-width=1) で使える。ソフト側は
  `eda/cpu_riscv_veryl/src/sw/uart16550.h`。
- `Clint` — CLINT (msip / mtimecmp / mtime、SiFive/QEMU virt 互換配置、
  `src/clint.veryl`)。`o_mtip`/`o_msip` が Core の mip に、`o_mtime` が
  `time` CSR に繋がる。
- `Plic` — PLIC (`src/plic.veryl`、SiFive/QEMU virt 互換配置、0x0C00_0000)。
  単一ハート 2 コンテキスト (0 = M → mip.MEIP、1 = S → mip.SEIP)、ソース
  1 = UART (`NUM_SOURCES` 既定 4)。レベルトリガのゲートウェイ (claim で
  in-service、complete で解放)。`Top` の `ENABLE_PLIC` (既定 1) で
  切替、0 のときは UART 割込が MEIP 直結 (Nano 9K ラッパーは 0)。
  検証: `test/data/plic_test.S` + `test_plic` (UART の THRE 割込を使って
  M コンテキストの claim/complete、しきい値マスク、mideleg.SEIP による
  S コンテキスト配送)。
- `SysInfo` — フリーランニングサイクルカウンタ + クロック周波数定数 (`src/sys_info.veryl`)
- ペリフェラル共通のバス規約: 常時 ready、書込はハンドシェイクのサイクルで
  反映、読出はハンドシェイク時にレジスタ値をサンプルして翌サイクルに
  `rvalid` を返す (UART の DATA 読出は同サイクルに RX FIFO を pop)。
  組合せ応答 (`rvalid` を同サイクルに返す) は **禁止**。
- `Hub75` — HUB75 LED マトリクスコントローラ + 8 色 VRAM (`src/hub75.veryl`)。
  fpga_samples の Chisel `HUB75Controller` の Veryl 移植、階調制御なし
  (RGB 各 1 bit = 8 色) 単一パネル版。VRAM (1 byte/pixel) は内部に保持し、
  CPU からはメモリマップでフラットなバイト配列として見える。
- `TextConsole` — 40×22 文字コンソールの CPU 側ペリフェラル (`src/text_console.veryl`)。
  CPU バス書込を char-RAM 書込ポートのパルス信号に変換するだけ。実体の
  char RAM (dual-clock dual-port BSRAM) と 8×8 ASCII フォント ROM、
  1280×720 タイミング生成、ピクセルパイプラインは FPGA wrapper 側の
  `text_console_renderer.sv` にあり、出力は `dvi_out` (Veryl 依存、
  `external/dvi_out/`) → OSER10 ×4 → TMDS。

詳細は `doc/` 以下を参照。

## アドレスマップ (`Top` 既定)

```
0x0000_0000 .. 0x0000_1FFF    Memory       (8 KiB)
0xA000_0000 .. 0xA000_003F    Gpio         (+0x0: OUT R/W, +0x4: IN R/O)
0xA000_1000 .. 0xA000_1007    Uart         (+0x0: DATA,  +0x4: STATUS)
0xA000_2000 .. 0xA000_2007    SysInfo      (+0x0: CYCLE, +0x4: FREQ)
0xA000_4000 .. 0xA000_4FFF    TextConsole  (40×22 cells, char + 4bit fg/bg)
0xA000_3000 .. 0xA000_300F    SpiMaster    (SD カード SPI、DATA/CTRL/STATUS)
0xA000_5000 .. 0xA000_5FFF    Hub75        (8 色 HUB75 VRAM、1 byte/pixel)
0xA000_7000 .. 0xA000_703F    (予備)       DMemDecoder の `ext` スロット。Top では未使用
                                            (0xDEAD_BEEF)、TopDdr3 で DDR3 制御レジスタ
0xA000_9000 .. 0xA000_903F    EthMac       RMII Ethernet MAC (TopDdr3 のみ、TX/RX FIFO、MDIO、
                                            IRQ、MAC フィルタ、doc/ethernet.md)
0xA000_8000 .. 0xA000_803F    SdHostCtrl   ネイティブ SD 4-bit ホスト (TopDdr3 のみ、
                                            ARG/CMD/STATUS/RESP0-3/CTRL/DATA、doc/sd_host_ctrl.md)
0x0200_0000 .. 0x0200_FFFF    CLINT        (+0x0: msip, +0x4000: mtimecmp lo/hi,
                                            +0xBFF8: mtime lo/hi)
0x0C00_0000 .. 0x0C3F_FFFF    PLIC         (+4*id: priority, +0x1000: pending,
                                            +0x2000/+0x2080: enable M/S,
                                            +0x200000/+0x201000: threshold M/S,
                                            +4: claim/complete)
```

Gpio レジスタ:

- `+0x0` OUT (R/W): `o_out` を駆動。FPGA wrapper では下位 6 bit が
  オンボード LED (active-low) に出る。
- `+0x4` IN  (R/O): `i_in` の値をそのまま返す。Tang Nano 9K Pmod では
  `[7:0]` に Pmod ベースボード上の 8 つの push スイッチ (LVCMOS15,
  pins 79..86) が割り当てられ、wrapper 側 2 段 FF 同期化器を通って
  CPU 側に届く。スイッチは押下時アクティブロー (上位 24 bit は 0)。

UART レジスタは **16550 互換** (バイトアドレス、`+n` は 0xA000_1000 からのオフセット):

- `+0` RBR (R: RX FIFO pop) / THR (W: TX FIFO push)。LCR.DLAB=1 のときは DLL。
- `+1` IER (bit0 ERBFI = 受信割込、bit1 ETBEI = 送信空割込)。DLAB=1 で DLM。
- `+2` IIR (R: bit0=割込なし、bits[3:1]=010 受信 / 001 送信空、bits[7:6]=11
  で FIFO 有効) / FCR (W: bit1 RX FIFO クリア、bit2 TX FIFO クリア)。
- `+3` LCR (DLAB のみ意味を持つ、8N1 固定)、`+4` MCR (保持のみ)、`+7` SCR。
- `+5` LSR: bit0 DR (受信データあり)、bit5 THRE (TX FIFO 空 — 以後 16 byte
  まで連続書込可)、bit6 TEMT (シフタも空)。
- ボーレートは合成時の `UART_BAUD_DIV` 固定。DLL/DLM は読み書きできるが無効。
- 読出は要求バイトを 4 レーン全部に複製して返すので LB/LBU でどのオフセットも読める。
  SW/SH で書いても対象は `addr[2:0]` の 1 レジスタだけ。

UART 割込 (`o_interrupt` = IER に応じた RDA / THRE) は PLIC のソース 1。
`ENABLE_PLIC=0` のときだけ `MEIP` に直結される。

CLINT レジスタ (0x0200_0000、64 KiB):

- `+0x0000` msip (bit0 R/W) → `mip.MSIP`
- `+0x4000` / `+0x4004` mtimecmp lo/hi、`+0xBFF8` / `+0xBFFC` mtime lo/hi (R/W、
  毎クロック +1)。`mip.MTIP` = mtime ≥ mtimecmp。`time`/`timeh` CSR は
  この mtime を返す。mtimecmp は hi → lo の順に書く (途中の一致を避ける)。
  DT の timebase-frequency = CPU クロック (27 MHz)。
- 検証: `test/data/clint_test.S` + `test_clint` (`Top` 上で time CSR、
  タイマ割込、msip 割込、mtime 書込を確認、結果は GPIO OUT に
  0x600D0000 / 0xBAD0xxxx)。

SysInfo レジスタ (R/O):

- `+0x0` CYCLE: リセット解除後から毎クロック +1 する 32 ビットカウンタ
  (約 159 秒で 27 MHz でラップ — ソフト側でラップ処理を行うこと)
- `+0x4` FREQ : `Top` の `CLOCK_FREQ_HZ` パラメータ値 (Hz)。FPGA 上では
  Tang Nano 9K の 27 MHz オンボードクロックを反映 (`32'd27_000_000`)。

TextConsole (DVI 文字コンソール、40 列 × 22 行、カラー対応):

- 各セルは **2 バイト**: 低位 = ASCII char、高位 = attr (`{bg[3:0], fg[3:0]}`)。
- アドレス計算:
  ```
  byte_addr = 0xA000_4000 + (row << 7) + (col << 1) + plane
    plane = 0 → char バイト
    plane = 1 → attr バイト
  ```
  CPU は **SB を 2 回** で 1 セルを更新する。SH/SW は HW でレーン 1 つしか拾わないため未対応。
- col >= 40 や row >= 22 の領域 (ストライド 64 セル / 128 byte の余り) に書いても表示には反映されない。
- attr のフォーマット (`{bg, fg}`、各 4 bit IRGB): bit3=明度、bit2=R、bit1=G、bit0=B → 16 色 (CGA / VGA 互換):
  ```
  0 黒          4 暗赤        8 暗灰         C 明赤
  1 暗青        5 暗紫        9 明青         D 明紫
  2 暗緑        6 黄/茶       A 明緑         E 明黄
  3 暗シアン    7 薄灰        B 明シアン     F 白
  ```
  各チャンネル: I=0 → bit=AA/00、I=1 → bit=FF/55。
- char/attr RAM はリードバックで **最後に書いた 1 バイト** を返すだけで、実際の RAM 内容は返さない (読み戻しが必要なら CPU 側でシャドウすること)。
- 表示は 1280×720 @ 60 Hz。各グリフは 32×32 px (8×8 ASCII フォントを 4× 拡大)。
- 電源投入直後の char/attr 内容は不定 (Gowin BSRAM は config で 0 になることが期待されるが要実機確認)。ユーザコードの最初の `console_clear` で意図した attr (例: 白文字/黒背景) で全セルを塗りつぶすこと。

Hub75 (HUB75 LED マトリクスパネル、8 色、1 bit/コンポーネント):

- `src/hub75.veryl` が VRAM + シフトレジスタ制御 FSM + FM6126A 初期化を 1
  モジュールに統合。fpga_samples の Chisel `HUB75Controller` の移植で、
  パラメータは `PANEL_WIDTH` (既定 64) / `PANEL_HEIGHT` (既定 32、≤ 32) /
  `CLOCK_DIVIDER` (HUB75 clk 周期 = `2*(N+1)` sysclk)。階調制御は廃し、
  R/G/B 各 1 bit の組合せで 8 色固定。
- VRAM = 1 byte/pixel: `byte_addr = 0xA000_5000 + row*WIDTH + col`、
  bit2=R / bit1=G / bit0=B、bits[7:3] は無視。64×32 で 2 KiB (= Gowin
  BSRAM 1 ブロック)。SB で 1 ピクセル更新; SH/SW は `addr[1:0]` レーンの
  1 バイトのみ拾う (TextConsole と同じ規約)。読出は最後に書いたバイトを
  返すシャドウレジスタ。
- ピン: `row_a..row_e` (5 bit 行選択), 単一の `{r,g,b}` 三線, `oe`
  (high=暗), `lat`, `clk`。`r/g/b` は 1 セットのみなので 1/HEIGHT スキャン
  (例: 1/32 スキャン 64×32) を想定。上下半分割の標準パネルを使う場合は
  FPGA wrapper 側で上半 / 下半をペアにする外殻が必要。
- FPGA wrapper (`eda/cpu_riscv_veryl/src/tangnano9k_pmod/top.sv`) で
  Pmod PORT0 + PORT1 に結線済み。fpga_samples の `pmod_hub75` レイアウト
  と同じピン割当 (clk=33 / r[0]=42 / b[0]=35 / ... pmod0/pmod1 配下) で、
  `[0]` と `[1]` には同じビットをミラーで出力する。ピン割当は
  `tools/mappmod` (fpga_samples 由来の Rust ツール) が
  `eda/mod/pmod_hub75/pmod_pins.csv` と
  `eda/targets/tangnano9k_pmod/pmod_ports.csv` を入力に
  `pins.cst.template` 末尾へ追記する形で自動生成 (`make pins.cst`)。

## bootrom メモリレイアウト / UART ブートローダ

8 KiB BSRAM の配置 (新レイアウト):

```
0x0000 .. 0x000F : bootrom .isr_vector (リセットベクタ — j _boot_start)
                    ↑ FPGA config 直後はここに 4B のジャンプが入る
                    ↑ UART ロード後はユーザの reset stub に上書きされる
0x0010 .. 0x0FFF : ユーザプログラム .text/.rodata/.data ロード領域
                    (合計 4080 B 以下、bootrom 起動直後はゼロ埋め)
0x1000 .. 0x1FFF : bootrom .text/.rodata/.data/.bss + bootrom 動作中スタック
                    ↑ ユーザコード起動後はユーザの .bss + スタックが乗る
```

リセット (PC=0x0000) 直後の挙動はその時点の BSRAM 内容に依存する:

- 電源投入直後 → bootrom の `.isr_vector` が `j _boot_start` (= 0x1000+) で
  bootrom main を起動。
- UART ロード後 → ユーザの reset stub (sp 設定 + .bss クリア + j main) で
  ユーザコードを再起動 (BSRAM はソフトリセットでクリアされない)。
- bootrom に戻りたいときは FPGA を再 config (`make run` 再実行)。

bootrom はメインループで LED を 250 ms 毎にローテーションしつつ UART を
ポーリングし、`"LOAD"` (4 byte magic) を受信するとダウンロードモードに入る。
プロトコル:

```
PC → MCU: "LOAD"
MCU → PC: "READY\r\n"
PC → MCU: <little-endian u32: length> <length bytes>
MCU → PC: "OK\r\n"   (成功 — 0x0000 にジャンプ)
          "ERR\r\n"  (length 0 または 4 KiB 超)
```

ホスト側送信スクリプト: `eda/cpu_riscv_veryl/tools/uart_load.py`
(pyserial 必須)。

```sh
./eda/cpu_riscv_veryl/tools/uart_load.py /dev/ttyUSB1 prog.bin
```

ユーザプログラムは `0x0000` 始まりでリンクする必要がある。テンプレート
として `eda/cpu_riscv_veryl/src/sw/user.ld` を共有のリンカスクリプトとして
用意しており、`.text.init` セクションに先頭の entry 関数を配置する規約。
ユーザの `.bss` は HIGH 領域 (0x1000-0x1FFF) に配置されるため、entry stub で
`_bss_start.._bss_end` をゼロクリアしてから `main` を呼ぶ必要がある (既存
サンプルの `start()` を参照)。スタックは `sp = 0x2000` に設定して下方向に
伸ばす (上位 4 KiB を BSS+スタックで共有)。

サンプルユーザプログラム:

- `user_blink.c` — bootrom と逆方向に LED を回すだけ。
- `user_console.c` — DVI テキストコンソール (40×22) にバナー、印字可能
  ASCII 一覧、四角フレーム、CPU クロック値、ティック/サイクルカウンタを
  表示する。`*(volatile uint8_t*)(0xA000_4000 + (row<<6) + col)` への
  バイト書込み API の使用例。
- `user_hub75.c` — 64×32 HUB75 LED マトリクスのデモ。上半分に 8 ストライプ
  のカラーバー (BLACK..WHITE)、下半分に SW3 で切替わる 3 種類のアニメ
  (バウンスドット / スキャンライン / チェッカ) を描画。SW0..SW2 が
  動的部分の R/G/B ビットを直接コントロール、SW7 で一時停止。
  `*(volatile uint8_t*)(0xA000_5000 + row*64 + col)` への書込み API の
  使用例。

ビルド + 転送ターゲット:

```sh
cd eda/cpu_riscv_veryl
make user_blink                       # src/sw/user_blink.bin を生成
make user_blink-load PORT=/dev/ttyUSB1  # ↑ を bootloader 経由で送信

make user_console                     # src/sw/user_console.bin を生成
make user_console-load PORT=/dev/ttyUSB1

make user_hub75                       # src/sw/user_hub75.bin を生成
make user_hub75-load PORT=/dev/ttyUSB1
```

`PORT` を省略すると `/dev/ttyUSB1` (Tang Nano 9K の 2 番目の FTDI I/F)。

## 合成上の注意点 (Gowin GW1NR-9C)

- レジスタファイルは rs1 用 / rs2 用の **2 本のミラー配列** (`regfile_rs1` /
  `regfile_rs2`、各 1W + 1 非同期 R、リセットなし) に
  `#[sv("syn_ramstyle=\"distributed_ram\"")]` を付けて分散 RAM (RAM16SDP)
  に推論させる。1 本の配列に 2 読出ポートを付けると (リセットの有無に
  かかわらず) GowinSynthesis 1.9.11.03_edu の RAM 推論が **セグフォルト**し、
  属性なしの 2 本構成でも同様に落ちる。FF に落とす (`registers`) と読出
  マルチプレクサで LUT が約 1,200 増え、Tang Nano 9K では配線が通らない。
- Tang Nano 9K (DVI + HUB75 込み) は 2026-09 時点で Logic 86% / **CLS 97%**。
  ここから先の機能追加 (M/A 拡張、S-mode、MMU) は Tang Primer 20K 側で行う
  (`doc/linux_port_plan.md`)。
- `Memory` は SUG550E §5.16 Example 3 (`rw_check`) のスタイルで書く。2R+1W は
  GW1NR-9C では DPB に推論できず 8 BSRAM (4 レーン × 2 SDPB ミラー) になるが、
  プリミティブを直接インスタンス化しない範囲ではこれが最小。
- gw_sh は CLI 起動でも Qt を要求するので `QT_QPA_PLATFORM=offscreen` 必須。
  さらに X/Wayland セッション内では `DISPLAY`/`WAYLAND_DISPLAY` が立っていると
  offscreen 指定でも GLX 初期化を試みて "Could not initialize GLX" で abort
  するため、`env -u DISPLAY -u WAYLAND_DISPLAY` で外す (`eda/build_gowin.mk`
  で対応済み)。

## バス構造 (Linux 化に向けた拡張の土台)

```
Core.ibus ──────────────────────────────► Memory.ibus
Core.dbus ─► DMemDecoder ─┬─► Memory.dbus
                          ├─► Gpio / Uart / SysInfo / TextConsole / Hub75
                          └─► (miss: ready=1, rdata=0xDEAD_BEEF)
```

- Core の MEM 段はロードを「ハンドシェイクまで `valid` 保持 → `rvalid` まで
  stall」、ストアを「ハンドシェイクまで stall (posted write)」で扱う。
  IF 段は `FetchUnit` 経由で単一 outstanding の読出を発行する。
- 遅いスレーブ (DDR3 ブリッジ、キャッシュ、CDC FIFO 等) は `ready` を
  下げる / `rvalid` を遅らせるだけで接続できる。応答は必ずハンドシェイクの
  **翌サイクル以降** に返すこと。
- 新しいマスタ (将来の PTW など) を追加する場合は `BusIf` のアービタを
  `Core.dbus` と `DMemDecoder.bus` の間に挟む。

## 命名規則

Veryl の規約に従い `snake_case` を使用。
Chisel の `camelCase` 識別子は対応する `snake_case` に変換する。

新規ファイルを `src/` に追加した場合は、FPGA 合成プロジェクト
`eda/cpu_riscv_veryl/project.tcl` の `add_file` 列にも追加することを忘れない
(Makefile 経由で `veryl build` は自動だが、project.tcl は手動更新)。

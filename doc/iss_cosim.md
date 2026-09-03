# RTL コアと ISS の突き合わせ検証 (lock-step / trace 比較) 調査メモ

(2026-09-02 調査。`doc/linux_port_plan.md` §7「検証手段」の詳細版。)

対象: riscv-veryl (RV32IC + Zicsr, M/U, 5 段 in-order, Verilator via `veryl test`)。
将来 S-mode + Sv32 + 割込で Linux をブートすることを前提に、数百万命令規模まで
スケールする検証手法を整理する。

## 0. ローカル環境の現状 (2026-09 時点)

| ツール | 状態 |
|---|---|
| `spike` | **未インストール** (`which spike` 空) |
| `qemu-system-riscv32` | `/usr/bin/qemu-system-riscv32` 8.2.2 (Debian) あり |
| `qemu-riscv32` (user-mode) | 未インストール |
| Sail `sail_riscv_sim` / `riscv_sim_RV32` | 未インストール |
| RISCOF (pip) | 未インストール |
| riscv-tests | `~/repos/seccamp_riscv_cpu/external/riscv-tests` (a184cc8, 2022-08) |
| gcc | `~/riscv64-unknown-elf-gcc` 8.3 (SiFive)。`-march=rv32ic` ビルド済 (`tools/build_riscv_tests.sh`) |
| 参考実装 | `~/repos/Hazard3/test/sim/riscv-compliance/` に **RISCOF + spike_simple 参照 + DUT plugin** の完成形あり (`config.ini`, `hazard3/riscof_hazard3.py`, `hazard3/env/model_test.h`)。そのまま雛形に使える |
| 本コアの既存トレース | `src/core.veryl:1076-` `CORE_TRACE` (`[CORE] pc=%h x%0d <- %h` / `TRAP` / `MRET` 行)、`KANATA_TRACE` |

## 1. Spike (riscv-isa-sim) のログと RTL トレース比較

### 1.1 オプション (spike_main/spike.cc の help より)

- `-l` : 実行ログ (逆アセンブル行)。`--log=<file>` で出力先指定。
- `--log-commits` : コミットログ (レジスタ/メモリ/CSR 書込を 1 命令 1 行)。
- `--instructions=<n>` 停止、`--pc=<addr>` エントリ上書き、`-m<a:m,b:n>` メモリ領域 (4 KiB 整列)、
  `--isa=rv32ic_zicsr_zifencei`、`--priv=mu`、`--real-time-clint`、`--pmpregions=0`、`--triggers=0`。
- 以前は `configure --enable-commitlog` が必須だったが、現行 master では help に build 条件の記載はなく
  常時有効の模様 (**要確認**)。

### 1.2 ログ形式 (riscv/execute.cc, processor.cc の fprintf を確認)

`-l` の逆アセンブル行:
```
core   0: 0x80000000 (0x00000093) li ra, 0
```
`--log-commits` のコミット行 (`"core%4d: " "%1d " <pc> " (" <insn> ")"` の後に書込リストが続く):
```
core   0: 3 0x80000004 (0x00000093) x1  0x00000000
core   0: 3 0x80000010 (0x00c12503) x10 0x00000042 mem 0x8000200c
core   0: 3 0x80000014 (0x00a12623) mem 0x8000200c 0x00000042
core   0: 3 0x80000018 (0x30047073) x0  0x00001800 c768_mstatus 0x00001800
```
- 2 列目の `3`/`0` は **特権レベル** (3=M, 1=S, 0=U)。
- レジスタ書込は `" %c%-2d "` (`x1 `, `f2 `)、CSR は `" c%d_%s "` (番号_名前、例 `c768_mstatus`, `c833_mepc`)。
- ロードは `mem <addr>` のみ、ストアは `mem <addr> <data>` (data 幅はアクセスサイズ)。
- 値は XLEN に応じ `0x%08x` / `0x%016x`。C 命令は `(0x4501)` のように 16 bit 幅で出る。
- **例外/割込は `-l` 側に** `"core %3d: exception %s, epc 0x%0*x"` と
  `"core %3d:           tval 0x%0*x"` (debug フラグ = `-l` 有効時のみ) が出る。
  コミット行側のトラップ命令の扱い (mstatus/mepc/mcause の CSR 書込がその行に載るか) は
  バージョン依存 — **実物で確認要**。
- `spike-log-parser` (spike_main/spike-log-parser.cc) が公式パーサ例。

### 1.3 他プロジェクトのやり方

- **Ibex (lowRISC)** — `dv/cosim/cosim.h` の抽象クラスを Spike で実装 (`spike_cosim.cc`, `libriscv` を
  ライブラリとしてリンク、`processor_t::step(1)` と `state.log_reg_write / log_mem_read / log_mem_write` を読む)。
  RTL 側は **RVFI + 拡張 (`rvfi_ext_*`: mcycle, mip, nmi, debug_req, irq_valid)** を出す。API:
  - `step(write_reg, write_reg_data, pc, sync_trap, suppress_reg_write)` — 1 命令進めて rd/pc を比較。
    `sync_trap=true` の時は ISS を進めず「同じ例外が起きるか」を検証。
  - `set_mip(pre_mip, post_mip)` — 割込ペンディングを注入 (pre は割込判定用、post は次命令が観測する値)。
  - `set_nmi`, `set_debug_req`, `set_mcycle` (**mcycle は RTL 値を ISS に押し込む**), `set_csr`,
    `notify_dside_access(DSideAccessInfo)` (D 側バス観測値と ISS のアクセス列を順序比較、bus error 注入も),
    `set_iside_error(addr)`, `get_errors()`, `backdoor_{read,write}_mem`.
  - 割込/デバッグ要求は **IF→ID 遷移時にサンプルし RVFI パイプで持ち回り**、その命令が retire した時点で
    `set_mip` してから `step`。命令間で割込が入るケースは `rvfi_ext_irq_valid` で別イベントとして通知。
- **CVA6** — Spike を "tandem" モード (DPI ライブラリ) で毎命令比較、CSR/割込は DPI で同期 (Issue #2317 で拡張中)。
- **VexRiscv** — `src/test/cpp/regression/main.cpp` に自前 C++ ISS `RiscvGolden` を内蔵。
  `lastStageIsFiring` で `riscvRef.step()`、`lastStagePc` / `lastStageRegFileWrite_*` を比較、
  `timerInterrupt/externalInterrupt/softwareInterrupt` を `riscvRef.ipInput` に注入、mtime は外部 (`utime`) 供給。

## 2. RVFI / riscv-formal

RVFI (YosysHQ riscv-formal `docs/rvfi`) は retire 1 命令ごとのスナップショット。コア信号 (NRET=1, XLEN=32):

```
rvfi_valid, rvfi_order[63:0], rvfi_insn[31:0], rvfi_trap, rvfi_halt, rvfi_intr,
rvfi_mode[1:0], rvfi_ixl[1:0],
rvfi_rs1_addr/rs2_addr[4:0], rvfi_rs1_rdata/rs2_rdata[31:0],
rvfi_rd_addr[4:0], rvfi_rd_wdata[31:0]   (rd=x0 のとき wdata=0)
rvfi_pc_rdata[31:0], rvfi_pc_wdata[31:0]
rvfi_mem_addr[31:0], rvfi_mem_rmask/wmask[3:0], rvfi_mem_rdata/wdata[31:0]
任意: rvfi_csr_<name>_{rmask,wmask,rdata,wdata}[31:0]  (mstatus, mie, mip, mepc, mcause, mtval, ... 各 CSR)
```
規約: トラップ命令は `rvfi_trap=1` で `pc_wdata` は「次の命令アドレス」(ハンドラではない)。
ハンドラ先頭命令が `rvfi_intr=1`。`rvfi_insn` は展開前の生エンコーディング (C 命令なら下位 16 bit)。
形式検証 (SymbiYosys) 用途だが、**lock-step の retire インタフェースの事実上の標準**でもあり、Ibex/CV32E40X/Hazard3 等が採用。

## 3. Sail RISC-V モデルと TestRIG / RVFI-DII

- Sail モデル (`riscv/sail-riscv`) は RISC-V 公式ゴールデン。M/S/U + Sv32/39/48/57、`build_simulator.sh` で
  `build/c_emulator/sail_riscv_sim` を生成、JSON `--config` で misaligned 等を設定。riscv-arch-test の参照モデル。
- **RVFI-DII** (CTSRD-CHERI/TestRIG `RVFI-DII.md`): ソケット経由で 8 byte の命令パケット
  (`insn[31:0], time[15:0], cmd[7:0] (0=EndOfTrace=reset, 1=Instruction), pad`) を **直接注入** し、
  88 byte の RVFI トレースパケットを返す。命令メモリ/分岐予測をバイパスする専用モードが DUT 側に必要。
  ランダム命令列を Sail と DUT の両方に流して差分を取る (fuzz 的)。
- 本プロジェクトへの適合: 強力だが「フェッチをバイパスする DII モード」の実装コストが高く、
  Linux ブート (実プログラム) との相性は薄い。後回しで良い。

## 4. QEMU

- `qemu-system-riscv32 -M virt -d in_asm,exec,nochain -singlestep` (8.2 では `-one-insn-per-tb`) で命令列は取れるが、
  レジスタ値は `-d cpu` (TB 単位) か **TCG plugin `execlog`** (`-plugin libexeclog.so,reg=*` で書込レジスタ追跡) が必要。
- 長所: ローカルに既にある、Linux が速く動く、virt マシンの CLINT/PLIC/UART が揃っている。
- 短所: (1) mtime/割込タイミングが RTL と決定的に一致しない (icount モードでも命令数基準)、
  (2) CSR 書込やトラップの逐次ログが弱い、(3) ライブラリとして lock-step 駆動する公式 API がない、
  (4) 周辺 (0xA000_xxxx) が本 SoC と違う。→ **「Linux が動く正解イメージ/デバイスツリーの検証」や
  bring-up 中の参考ログ用**に留め、lock-step の参照モデルには不向き。

## 5. 小型エミュレータを DPI-C で組込む案

| 候補 | ISA | 特徴 |
|---|---|---|
| **mini-rv32ima** (cnlohr) | rv32ima + Zicsr + Zifencei, M-mode のみ, MMU なし | ヘッダ 1 本 (~400 行)、`MINIRV32_IMPLEMENTATION` + フックマクロ (`MINIRV32_HANDLE_MEM_LOAD_CONTROL/STORE_CONTROL`, CSR 系) で周辺を差替え可能、`MiniRV32IMAStep()` で n 命令ステップ。nommu Linux が動く。**C 拡張・S-mode・Sv32 なし** |
| **rv32emu** (sysprog21) | RV32IMAFC, xv6-rv32 ブート、S-mode/Sv32 あり | ライブラリ API は整備途上、JIT 等が重い。DPI 組込には切り出しが必要 |
| riscv-rust / rvemu (Rust) | RV64 中心 | FFI が増えるので DPI 組込には不利 |
| ultraembedded/exactstep | RV32IMAC/RV64 | 「cosimulation 用ライブラリ」を明示、CSR/MMU あり |
| **Spike (libriscv)** | 全部 | Ibex/CVA6 が実証済み。Sv32 + S-mode + 割込を最初から持つ |

結論: 「今すぐ M-mode で軽く比較」なら mini-rv32ima が最小コストだが、Sv32/S-mode/C が無いので
Linux 段階では使えない。**最終的に Linux まで持っていくなら最初から Spike ライブラリ組込 (Ibex 方式)** が
書き直しがなく、TestRIG 的な参照 (Sail) と同じ意味論で検証できる。

## 6. riscv-arch-test / RISCOF

- RISCOF は各テストを DUT と参照 (Sail または Spike) で走らせ、`begin_signature..end_signature` 間のメモリ
  ダンプ (**signature ファイル、1 word/行の 8 桁 hex**) を diff する。lock-step ではなく
  「命令ごとのカバレッジ網羅 + 最終状態一致」。
- DUT plugin (`riscof_<dut>.py`) は `initialise / build / runTests` の 3 メソッド、`<dut>_isa.yaml` /
  `<dut>_platform.yaml` (riscv-config 形式)、`env/model_test.h` (`RVMODEL_BOOT`, `RVMODEL_HALT`,
  `RVMODEL_DATA_BEGIN/END`, `RVMODEL_IO_*`) と `env/link.ld` が必要。Hazard3 の plugin では
  `RVMODEL_HALT` = `0xC000_0008` への `sw` でシミュレータ終了、`--sigfile` で signature を吐く実装。
- コマンド: `riscof arch-test --clone`, `riscof validateyaml --config=config.ini`,
  `riscof run --config=config.ini --suite=riscv-arch-test/riscv-test-suite --env=.../env`。
- 注意: riscv-config の misa 記述が厳格 (Hazard3 は「正しい値が受理されないので嘘を書いた」とコメント)。
  gcc 8.3 は `_zicsr` 付き march を受け付けないので plugin の `-march` 生成を書き換える必要あり (**要確認**)。

## 7. 非同期イベント (割込 / mtime) の扱い

- 原則: **参照モデル側の時間を RTL に従属させる**。Spike 単体の CLINT は `INSNS_PER_RTC_TICK` 命令ごとに
  mtime を進める (`--real-time-clint` で壁時計) ので、RTL と独立に走らせると割込タイミングは必ずずれる。
- Ibex 方式: 割込線を **IF→ID 通過時にサンプル**し、その命令の retire 時に `set_mip(pre, post)` →
  `step()`。mip の「割込判定に使う値」と「次命令が CSR 読出で見る値」を分けて渡す。mcycle は
  `set_mcycle(rtl_mcycle)` で毎ステップ上書き。mtime/mtimecmp MMIO は `notify_dside_access` 経由で
  RTL 観測値を ISS に見せる (ISS 内蔵 CLINT を使わない)。
- VexRiscv 方式: `ipInput` に RTL の割込線をそのまま与え、mtime は外部入力 `utime` を共有。
- 本コアは `Core` が `i_meip/i_mtip/i_msip` と `i_mtime[63:0]` を **入力**として持つ設計なので、
  「割込線と mtime を TB が生成し、同じ値を参照モデルに注入する」構成が素直に取れる (Ibex より簡単)。
  必要なのは「割込を採択した命令」の特定 = トラップ retire イベントに `interrupt=1, cause` を載せること。
- 割込採択の時刻差: RTL は WB でトラップ確定、ISS は step 直前に判定。**「RTL が割込トラップを retire した瞬間に
  ISS の mip をセットして step する」** ルールにすれば、判定タイミングの差を吸収できる。

## 8. 本プロジェクトへの推奨 (段階別)

### (a) 今すぐ: Spike `--log-commits` × `CORE_TRACE` の事後 diff

1. Spike をビルド (`riscv-software-src/riscv-isa-sim`, `./configure --prefix=$HOME/opt/spike && make -j`)。
2. riscv-tests ELF を Spike で実行:
   ```sh
   spike --isa=rv32ic_zicsr_zifencei --priv=mu --pmpregions=0 -m0x80000000:0x8000 \
         -l --log-commits --log=spike.log rv32ui-p-add
   ```
   `-l` と `--log-commits` を同時に付けると逆アセンブル行・コミット行・`exception` 行が同じ
   ストリームに混ざるので、パーサは `core   0: <priv> 0x` で始まる行だけをコミット行として拾う。
3. RTL 側は `CORE_TRACE` を拡張して **Spike と同じ列**を出す (現行 `[CORE] pc=%h x%0d <- %h` は
   rd 書込のみ、rd 無し命令/ストアが出ない):
   ```
   [CORE] 3 0x80000004 (0x00000093) x1 0x00000000
   [CORE] 3 0x80000014 (0x00a12623) mem 0x8000200c 0x00000042
   ```
   必要な追加: `wb_reg_valid` で retire 全命令を出す、`wb_reg_inst` は展開後なので **生の 16 bit
   エンコーディングを WB まで持ち回る** (もしくは比較時は insn を無視し pc/rd/mem のみ比較)、
   `csr_priv`、ストアの addr/data、ロードの addr、CSR 書込 (`mem_reg_csr_addr`, wdata)。
   x0 宛て書込は Spike は出さないので RTL 側もフィルタ。
4. Python コンパレータ (~100 行): 両ログを `(pc, rd, rd_val, mem_addr, mem_wdata, csr writes)` の列に正規化して
   zip 比較、最初の不一致で前後 20 命令を表示。**マスクすべき項目**: `mcycle/cycle/time/instret` 読出値、
   `mhartid`, `misa` (Spike は M 拡張ありで報告しうる → `--isa` で合わせる), Spike の `mstatus` 初期値
   (Spike は `mstatus.UXL` 等 RV32 では 0)、`mtval` の実装差 (illegal insn で tval=insn か 0 か)。
5. 落とし穴:
   - Spike の boot ROM は固定で `0x1000` にあり、本 SoC の RAM (`0x0000..0x1FFF`) と重なる。
     riscv-tests は `0x8000_0000` リンク (`RiscvTestHarness` BASE_ADDR) なので問題ないが、
     bootrom/ユーザプログラム (0x0 リンク) は Spike で直接走らせられない (**回避策要検討**: リンク先変更版を作る、
     または (b) のライブラリ組込でメモリマップを自前定義)。
   - `0xA000_xxxx` の周辺レジスタは Spike に無い → 周辺を触るプログラムは (a) では比較不可。
   - Spike は HTIF `tohost` を自動処理して終了するので `TOHOST_ADDR` の一致を確認。
   - 例外の CSR 書込 (mepc/mcause/mtval/mstatus) がコミット行にどう出るかはバージョン依存で要確認。

### (b) Linux bring-up 用: Verilator TB に DPI-C で参照モデルを組込む lock-step

- **参照モデル: Spike を `libriscv.a` + `libsoftfloat.a` + `libdisasm.a` としてリンク** (Ibex の
  `dv/cosim/spike_cosim.{h,cc}` を写経)。理由: S-mode/Sv32/割込/C を最初から持ち、Sail と同じ意味論で
  riscv-arch-test 参照にもなる。mini-rv32ima は M-mode/MMU 無しで Linux 段階に届かない。
- Veryl 側の統合: `veryl test` は `verilator --assert --binary -f <filelist> -o simv <compile_args>` を
  一時ディレクトリで実行する (`~/repos/veryl/crates/veryl/src/runner/verilator.rs:167-197`)。
  `[test.verilator].compile_args` に **絶対パスの `cosim_dpi.cpp` と `-CFLAGS -I$SPIKE/include`,
  `-LDFLAGS "-L$SPIKE/lib -lriscv -lsoftfloat -ldisasm"`** を足せば `--binary` でリンクされる見込み
  (`include_files` で cpp を temp dir にコピーして相対参照する手もある。**未検証**、`run_kanata.sh` の
  Veryl.toml 差替え方式を流用すると良い)。
- Veryl コアが出すべき retire インタフェース (RVFI 準拠 + Ibex 拡張、`Core` の出力ポートとして追加):
  ```
  o_rvfi_valid          : 1   retire (トラップ命令含む) パルス
  o_rvfi_order          : 64  retire 連番
  o_rvfi_insn           : 32  生エンコーディング (C は 16 bit)
  o_rvfi_pc_rdata       : 32
  o_rvfi_pc_wdata       : 32  次 PC (分岐先 / pc+2 / pc+4; トラップ時も「次命令」)
  o_rvfi_rd_addr        : 5   / o_rvfi_rd_wdata : 32 (x0 は 0)
  o_rvfi_rs1_addr/rs2_addr, rs1_rdata/rs2_rdata (デバッグ用、比較は任意)
  o_rvfi_mem_addr       : 32  / o_rvfi_mem_rmask, wmask : 4 / o_rvfi_mem_rdata, wdata : 32
  o_rvfi_trap           : 1   同期例外
  o_rvfi_intr           : 1   割込トラップとして retire (ISS には set_mip→step)
  o_rvfi_cause          : 32  / o_rvfi_tval : 32
  o_rvfi_mode           : 2   実行時特権 (csr_priv)、o_rvfi_mode_next : 2
  o_rvfi_csr_valid      : 1   / o_rvfi_csr_addr : 12 / o_rvfi_csr_wdata : 32 (書込のみ、複数書込は NRET 拡張か複数エントリ)
  o_rvfi_mip            : 32  この命令が観測した mip (set_mip 用)
  o_rvfi_mtime          : 64  同命令時点の i_mtime (ISS の time CSR/CLINT に反映)
  ```
  実装上は WB 段のレジスタ群 (`wb_reg_valid/pc/inst/wb_addr/wb_data`, `mem_exc*`, `csr_priv`, `mem_reg_csr_addr`)
  を束ねるだけで、既存 `CORE_TRACE` 生成箇所 (`src/core.veryl:1076`) が置換対象。
- TB 側ループ (`tb_core.veryl` の embed SV): `if (rvfi_valid) cosim_step(...)` を DPI import で呼ぶ。
  DPI 関数は `cosim_init(mem_base, size, elf)`, `cosim_set_mip(pre, post)`, `cosim_set_mtime(t)`,
  `cosim_notify_dside(addr, be, wdata, is_store)`, `cosim_step(pc, insn, rd, rd_val, trap, intr) -> ok`,
  `cosim_backdoor_read(addr)` (メモリ内容照合)。
- 周辺 (UART/GPIO/Hub75/CLINT): Spike 側は `simif_t::mmio_load/store` を実装し、
  RTL の観測値 (`notify_dside_access` の rdata) をそのまま返す「ミラー MMIO」にする。
  これで UART 受信のような非決定値も両者が同じ値を見る。
- 速度: Verilator 数十〜数百 kIPS に対し Spike は十分速く、ボトルネックは RTL 側。数百万命令は分オーダー。
  不一致時はその時点の `rvfi_order` を `KANATA_TRACE` / VCD の開始点に流用できる。
- MMU 段階: Spike に Sv32 と PTW があるので `--priv=msu` に変えるだけ。RTL 側は PTW のメモリアクセスが
  `rvfi_mem_*` に載らない (Ibex 同様、命令のデータアクセスのみ載せる) ようにし、A/D ビット更新方針
  (Sail の `--enable-dirty-update` 相当) を Spike の設定と合わせる。

### (b) の実装 (2026-09-04): `sim/linux/cosim.cpp` + `tb_linux.sv +cosim`

上記案を Linux ハーネス (`sim/linux/`, `doc/linux_sim.md`) に組込んだ。
RVFI 風の出力ポートは追加せず、Verilator の階層参照で WB 段の retire
レコード (`dut.core.wb_reg_*`) と MEM 段のトラップ情報 (`mem_exc*`,
`csr_trap_target`) を DPI-C 関数に渡す形にした (Core の I/F を変えない)。

- **Spike 側** (`cosim.cpp`): `simif_t` を実装した `cosim_sim_t` が 64 MiB
  の `mem_t` を 0x8000_0000 に置き、`processor_t` を 1 個生成
  (`isa=rv32imac_zicsr_zifencei_zicntr`, `priv=MSU`, `pmpregions=0`,
  `set_max_vaddr_bits(32)` — これを呼ばないと Spike は MMU 無し扱いで
  satp 書込が無視され、medeleg のページフォルトビットも WARL で落ちる)。
  `enable_log_commits()` により `state.log_reg_write / log_mem_read /
  log_mem_write` が命令毎に埋まるのでそれを比較に使う。
- **DPI 関数**: `cosim_init` / `cosim_load_lanes` (RTL と同じ lane hex を
  Spike の RAM にも積む) / `cosim_retire` (retire 毎) / `cosim_trap`
  (トラップ毎) / `cosim_finish`。同一サイクルに WB retire と MEM トラップが
  並ぶ場合は古い命令である retire を先に処理する。
- **比較項目**: step 前に pc と特権、step 後に rd 書込 (レジスタ番号と値、
  「RTL が書いたのに Spike が書かない」「その逆」も検出)、ロードのアドレス、
  ストアのアドレスと値 (バイトマスク考慮)、Spike が例外を起こしたのに RTL が
  retire した (またはその逆) こと。トラップは Spike 側の m/scause, m/sepc,
  m/stval と `state.pc == csr_trap_target` を確認。
- **非決定値の扱い**: 実装依存 CSR 読出 (cycle/time/instret/hpm*、
  mvendorid〜mconfigptr、mip/sip、tselect/tdata*) と MMIO ロード (Spike 側の
  `mmio_load` は 0 を返す) は RTL の rd 値を `XPR.write` で Spike に上書き
  (RTL が参照側)。`time` CSR は `time_counter_csr_t::sync(mtime)` で同期。
  CSR 書込は WARL マスクの違いが出やすいので **警告のみ** (先頭 20 件表示、
  件数を集計)。
- **割込**: Spike の `mip` は毎 retire 前に `backdoor_write_with_mask` で全
  クリアし、RTL が割込トラップを報告したときだけ cause ビットを立てて
  `step(1)` する。`step` は先頭で `take_pending_interrupt()` を呼ぶので、
  Spike も同じ命令境界で同じ割込を取る。WFI 後は
  `clear_waiting_for_interrupt()` (RTL の WFI は NOP)。
- **Spike に合わせた RTL 側の CSR 調整** (OpenSBI の probe が同じ経路を通る
  ように): mstatush / medelegh / menvcfgh / tinfo / mcontext / mconfigptr
  (RO 0)、menvcfg / senvcfg (FIOM のみ保持)、mcountinhibit (CY/IR、
  mcycle/minstret を実際に停止)、mhpmcounter3-31(h) / mhpmevent3-31 /
  hpmcounter3-31(h) (RO 0、mcounteren/scounteren の対応ビットは常に 0 なので
  S/U からは illegal)、medeleg マスクを 0xB3FE (cause 0 は C 対応では発生
  しない; Spike も Zca で落とす)、satp.ASID を 9 bit 保持。
- **性能**: RTL 側が支配的で、lock-step 有効時のオーバヘッドは 1 割程度。
  nommu Linux のブートは数分、OpenSBI + S-mode Linux のブートは 20 分程度。
- **結果**: nommu Linux 4,702 万命令 / OpenSBI + S-mode Linux 5 億 2,696 万
  命令 (ログインプロンプトまで) が不一致なし。初回は satp 書込直後の
  フェッチが旧変換のまま進む RTL の問題 (Linux の relocate が依存) を検出
  → SFENCE.VMA / satp 書込でパイプラインをフラッシュするよう修正した。
- 使い方は `doc/linux_sim.md` 参照 (`make linux COSIM=1`)。

### (c) 回帰: riscv-arch-test / RISCOF

- `pip install riscof`、参照は Spike (`spike_simple` plugin を Hazard3 からコピー) か Sail。
- DUT plugin: `veryl test` を直接呼ぶのは重いので、`riscv_test_harness.veryl` を流用した
  **単体 Verilator バイナリ `sim_riscof --bin x.bin --sigfile DUT-riscv_veryl.signature --cycles N`** を
  作り、Hazard3 の `riscof_hazard3.py` (`runTests` で objcopy → sim → signature) をほぼそのまま使う。
  `RVMODEL_HALT` は本 SoC なら `tohost` 書込 (`0x8000_1000`) に置換し、TB が `begin_signature..end_signature`
  (シンボルは ELF から `nm` で取得、または plugin が `--sig-begin/--sig-end` を渡す) を 1 word/行で dump。
- `isa.yaml`: `ISA: RV32ICZicsr_Zifencei`, `supported_xlen: [32]`, misa は Hazard3 同様に riscv-config が
  通る形に調整。`platform.yaml` で `mtime`/`mtimecmp` 実装を宣言。
- riscv-tests (現行 `make riscv-tests-test`) と併存させ、CI では (c) を常時、(b) は Linux イメージの
  スモークとして nightly 相当で回す運用が現実的。

## 9. 参考 URL

- Spike README / help: https://github.com/riscv-software-src/riscv-isa-sim , https://github.com/riscv-software-src/riscv-isa-sim/blob/master/spike_main/spike.cc
- Spike コミットログ実装: https://github.com/riscv-software-src/riscv-isa-sim/blob/master/riscv/execute.cc , https://github.com/riscv-software-src/riscv-isa-sim/blob/master/riscv/processor.cc , https://github.com/riscv-software-src/riscv-isa-sim/blob/master/riscv/clint.cc
- Spike ログパーサ例: https://github.com/riscv-software-src/riscv-isa-sim/blob/master/spike_main/spike-log-parser.cc
- Ibex Co-simulation: https://ibex-core.readthedocs.io/en/latest/03_reference/cosim.html , https://github.com/lowRISC/ibex/blob/master/dv/cosim/cosim.h , https://github.com/lowRISC/ibex/issues/1357
- CVA6 Spike tandem: https://github.com/openhwgroup/cva6/issues/2317
- VexRiscv RiscvGolden: https://github.com/SpinalHDL/VexRiscv/blob/master/src/test/cpp/regression/main.cpp
- RVFI 仕様: https://yosyshq.readthedocs.io/projects/riscv-formal/en/latest/rvfi.html
- TestRIG / RVFI-DII: https://github.com/CTSRD-CHERI/TestRIG/blob/master/RVFI-DII.md , https://riscv.org/blog/testrig-randomized-testing-of-risc-v-cpus/
- Sail RISC-V: https://github.com/riscv/sail-riscv , https://github.com/riscv/sail-riscv/blob/master/doc/ReadingGuide.md
- QEMU execlog plugin: https://www.qemu.org/docs/master/about/emulation.html
- mini-rv32ima: https://github.com/cnlohr/mini-rv32ima
- rv32emu: https://github.com/sysprog21/rv32emu ; exactstep: https://github.com/ultraembedded/exactstep
- RISCOF: https://riscof.readthedocs.io/en/stable/plugins.html , https://riscof.readthedocs.io/en/stable/arch-tests.html , https://github.com/riscv/riscv-arch-test
- ローカル参考: `~/repos/Hazard3/test/sim/riscv-compliance/riscv-arch-test/riscof-plugins/rv32/` (config.ini, hazard3/riscof_hazard3.py, hazard3/env/model_test.h)

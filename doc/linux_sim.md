# シミュレータ上での Linux 起動

`sim/linux/` は合成対象の `Top` をそのまま 64 MiB RAM 付きで Verilator に
かけるスタンドアロンのハーネス。コミット済みの RTL を一切変えずに、
CLINT / PLIC / 16550 UART / MMU を含む SoC 全体で Linux を走らせる。

## 構成

```
sim/linux/tb_linux.sv        Verilator トップ (Top を RAM 16M words で instance)
sim/linux/Makefile           verilator --binary ビルド、nommu / linux 実行ターゲット
sim/linux/riscv-veryl-nommu.dts   nommu (M-mode) 用 DTS
sim/linux/riscv-veryl.dts         S-mode + Sv32 (OpenSBI) 用 DTS
sim/linux/boot_nommu.S            リセットスタブ (a0=0, a1=DTB, jr 0x8000_0000)
tools/bin2lanehex.py              バイナリ → Memory の 4 レーン hex
```

- メモリマップは `Top` と同じ: RAM 0x8000_0000、CLINT 0x0200_0000、
  PLIC 0x0C00_0000、UART 0xA000_1000 (ns16550a, reg-shift 0)。
- `Top` の `START_ADDR` パラメータでリセットベクタを RAM 末尾のスタブ
  (0x83F0_0000) に向け、カーネル / OpenSBI は RAM 先頭に置く。DTB は
  0x83F8_0000。
- UART 出力は TX FIFO への push を横取りして stdout に出す。入力は
  `+input=<file>` の内容を `+input_at` サイクル以降にシリアルで叩き込む。
- `+quiet_cycles` で出力が止まったら終了、`+pc_sample` で PC / 特権 /
  mip を定期表示 (どこで止まっているかの粗い診断)。

## 実行

```sh
veryl build                      # target/*.sv を最新に
cd sim/linux
make                             # obj_dir/Vtb_linux
make nommu                       # mini-rv32ima の nommu イメージを取得して起動
./obj_dir/Vtb_linux +image=image2 +dtb=dtb +boot=boot \
    +input=input_busybox.txt +input_at=125000000 +input_gap=300000 \
    +quiet_cycles=80000000       # ログインしてコマンド実行 (下記)
```

## Spike lock-step (`+cosim`)

`obj_dir/Vtb_linux` には Spike (`local.mk` の `SPIKE` から辿った
`~/opt/spike/{include,lib}`) が DPI-C で組込まれており、`+cosim` を付けると
retire 毎 / トラップ毎に Spike を 1 step させて pc・特権・rd・メモリアクセス・
トラップ内容を比較する (`sim/linux/cosim.cpp`、設計は `doc/iss_cosim.md`
の (b))。不一致は直近 16 イベントと Spike の状態を出して `$finish`。

```sh
make nommu COSIM=1                       # +cosim 付きで起動
make linux COSIM=1 BR_OUT=~/work/rv32linux_sf
./obj_dir/Vtb_linux ... +cosim +cosim_log=spike.log   # Spike 側のコミットログも保存
```

終了時に `[cosim] done: retired=… traps=… csr_overrides=… mmio_overrides=…
csr_write_warnings=…` が出る。`csr_overrides` は実装依存 CSR 読出で RTL と
Spike の値が違った回数 (RTL 値で上書き)、`mmio_overrides` は MMIO ロードの
回数、`csr_write_warnings` は CSR 書込値の不一致 (警告のみ)。

### lock-step の結果 (2026-09-04)

| イメージ | retire 命令数 | トラップ数 | 結果 |
|---|---|---|---|
| nommu (mini-rv32ima) | 4,702 万 | 1,381 | `/init` 起動まで不一致なし (UART 無出力タイムアウトで停止) |
| OpenSBI + S-mode Linux | 5 億 2,696 万 | 23,455 | `riscv-veryl login:` まで不一致なし (13 億サイクル、約 30 分) |

lock-step で見つかった RTL の問題: **satp 書込直後の命令フェッチ**。Linux の
`relocate` は `csrw satp` の直後の命令フェッチが (VA ≠ PA なら) ページ
フォルトして stvec に飛ぶことに依存しているが、RTL は後続命令を旧変換で
既にフェッチ済みだったため 1 命令 (たまたま `nop`) 余計に実行していた。
SFENCE.VMA / satp 書込のコミットで IF/ID/EX をフラッシュして次命令を
再フェッチするよう修正 (`src/core.veryl` の `mem_flush`)。

## 結果 (2026-09-03)

### nommu / M-mode (mini-rv32ima のビルド済み rv32ima イメージ)

- `Image.ProfileTest` (Linux 5.18): カーネルが起動し `Run /init` 後に
  U-mode でベンチマークが走る (UART 出力なし)。
- `linux-6.1.14-rv32nommu-cnl-1` (busybox): **`buildroot login:` まで
  約 1.2 億サイクル**、`root` でログインし `cat /proc/cpuinfo`
  (`isa: rv32ima`, `mmu: none`)、`echo` が動作。Verilator 実行時間は
  数分。
- 使った機能: M-mode トラップ、割込 (CLINT タイマ)、M/A 拡張、
  16550 UART (割込なし、8250 のポーリング)。DTB はこちらのアドレス
  マップで書き直したもの (`riscv-veryl-nommu.dts`)。

### S-mode + Sv32 (OpenSBI + buildroot)

buildroot 2023.02.2 (`~/repos/CoreMP135_buildroot`) の
`qemu_riscv32_virt_defconfig` をベースに、initramfs 内蔵 + OpenSBI
fw_payload (Linux 5.15.43 を payload) の構成でビルド。
`make linux` で `fw_payload.bin` を RAM 先頭に置き、`riscv-veryl.dts` を
a1 で渡して起動する。

- **OpenSBI v1.2 は完走** (CSR プローブの不正命令トラップで PMP なし・
  MHPM なしを検出、`Boot HART Base ISA: rv32imac`、MIDELEG/MEDELEG 設定、
  S-mode へ遷移)。
- **Linux 5.15.43 は Sv32 有効でユーザ空間の起動まで到達**: ページング
  有効化直後の意図的な命令ページフォルト 1 回のみで残りは例外なし、
  initramfs 展開 (3.4 MB)、全ドライバ初期化、`Run /init as init process`、
  U-mode でのデマンドページング (cause 12/13/15) まで確認。約 3.8 億
  サイクル。
- 最初の 2 回の躓きはどちらもソフト側:
  1. buildroot が initramfs 組込み前のカーネルで fw_payload を作っていた
     (`make opensbi-rebuild` で解決)。
  2. ユーザランドが ilp32d (F/D 命令入り) だったため init が `fsd` で
     SIGILL。`BR2_riscv_custom` + IMAC + `BR2_RISCV_ABI_ILP32` で
     ビルドし直し (`~/work/rv32linux_sf`)。
- 切り分けに使った手: 同じ Image を QEMU virt で起動して正常
  (ソフト側 OK の確認)、`+trap_from` の同期例外トレース (どの命令で
  SIGILL になったか = `0x02853c27 fsd`)。
- 3 つ目の躓きは RTL 側のバグ: `Starting syslogd:` の直後に S 外部割込
  (cause 0x80000009) のストームで停止。`+irq_from` / `+io_from` の
  トレースで、OpenSBI の `csrs mip, STIP` (RMW) が PLIC 由来のハード
  SEIP を読み込み、ソフト書込可能な SEIP ビットに書き戻して固定して
  いたことを特定。仕様どおり mip の CSRRS/CSRRC ではソフト側 SEIP だけを
  RMW の対象にするよう `CsrUnit` を修正。
- **修正後、ソフトフロート版 (rv32imac / ilp32、glibc、busybox) が
  `riscv-veryl login:` まで起動し (約 9.9 億サイクル、init の eth0 待ち
  15 秒を含む)、`root` でログインして `cat /proc/cpuinfo`
  (`isa: rv32imac`, `mmu: sv32`)、`free`、`ls /`、`echo` が動作。**
  Verilator の実行時間は約 15 分。

```sh
cd sim/linux
make linux-prep BR_OUT=$HOME/work/rv32linux_sf      # sbi_*.hex / sdtb_*.hex / boot_*.hex
./obj_dir/Vtb_linux +image=sbi +dtb=sdtb +boot=boot \
    +input=input_linux.txt +input_after="login: " +input_gap=2000000 \
    +quiet_cycles=300000000
```

buildroot 側の要点 (`~/work/rv32linux_sf/.config`):
`BR2_riscv_custom` + RVM/RVA/RVC (F/D なし)、`BR2_RISCV_ABI_ILP32`、
`BR2_TARGET_ROOTFS_INITRAMFS`、`BR2_TARGET_OPENSBI_LINUX_PAYLOAD`。
全ビルド後に `make opensbi-rebuild` で payload を initramfs 入りカーネルで
作り直すこと (buildroot の依存順の都合)。

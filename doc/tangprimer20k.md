# Tang Primer 20K で動かす手順 / Running on the Tang Primer 20K

日本語の手順が先、英語は後半 ([English](#english)) にあります。

---

## 日本語

Tang Primer 20K (SOM + Dock) 上で RV32IMAC コア + 自作 DDR3 コントローラ +
周辺 (UART / CLINT / PLIC / SPI microSD / Ethernet) を合成し、ベアメタル
プログラムと Linux (OpenSBI + Sv32 Linux 5.15) を動かすまでの手順。

### 1. 必要なもの

ハードウェア:

- Tang Primer 20K SOM + Dock (DDR3 1 Gbit x16 は SOM 上、microSD スロットは
  SOM 側、RJ45 (RTL8201F、RMII) は Dock 側)
- USB ケーブル (Dock の USB-C: JTAG + UART の FT2232、UART は 2 つ目の
  ポート、115200 8N1)
- (Linux を SD から起動する場合) microSD カード
- (Ethernet ローダを使う場合) LAN ケーブルと PC 側の NIC (直結でよい)

ソフトウェア (`local.mk.example` を `local.mk` にコピーしてパスを設定):

| 変数 | 内容 |
|---|---|
| `VERYL` | Veryl 0.20 以降 (`cargo install veryl`) |
| `RISCV` | riscv64-unknown-elf GCC (rv32imac / ilp32 が出せるもの)。bootrom とユーザプログラムのビルドに必要 |
| `GW_SH` | Gowin EDA 1.9.11.03 の `gw_sh` (GW2A-18C 対応版) |
| `OPENFPGA_LOADER` | openFPGALoader (`--board tangprimer20k` 対応版) |
| `SPIKE` | (任意) riscv-isa-sim。シミュレーションの突き合わせ用 |

Linux イメージには Buildroot 2023.02 系のビルド (`BR2_riscv_custom`、
RV32 IMAC、`BR2_RISCV_ABI_ILP32`、`BR2_TARGET_ROOTFS_INITRAMFS`、
`BR2_TARGET_OPENSBI_LINUX_PAYLOAD`) が必要。要点は `doc/linux_sim.md`、
カーネルへの Ethernet ドライバ追加は `doc/ethernet.md` (`tools/kernel_add_rveth.sh`)。

### 2. RTL の生成と合成

```sh
make build                      # Veryl → SystemVerilog (target/)
cd eda/cpu_riscv_ddr3
make                            # 合成 + 配置配線 (約 2 分)
#   → build/tangprimer20k/impl/pnr/cpu_riscv_ddr3.fs
```

- bootrom (`src/sw/bootrom_ddr3.c`) は合成の前に自動でビルドされ、hex が
  BSRAM の初期値として埋め込まれる (RISC-V GCC が必要)。
- `project.tcl` の `set_option -route_option 1` は必須 (既定ルータは CLS 91 %
  で PR0004 になる)。タイミングは CPU 27 MHz / DDR3 pclk 74.25 MHz /
  RMII 50 MHz を満たすこと (`build/.../cpu_riscv_ddr3_tr_content.html`)。
- リソースの目安: Logic 80 % / CLS 91 % / BSRAM 27/46 (2026-09 時点)。

### 3. 書き込み

```sh
cd eda/cpu_riscv_ddr3
make run        # SRAM へ (電源を切ると消える)
make deploy     # Flash へ (電源投入時に自動ロード)
```

`make run` は `openFPGALoader --board tangprimer20k --write-sram <fs>` 相当。
複数の Gowin ボードを繋いでいる場合は `openFPGALoader --detect` で IDCODE を
確認し、`--busdev-num <bus>:<dev>` で Primer 20K (GW2A) を指定する
(`/dev/ttyUSB*` の番号は再列挙で変わるので当てにしない)。

### 4. 起動シーケンスと UART

UART (115200 8N1) を開いてリセットすると bootrom が次の順で動く:

1. DDR3 初期化 + 自動キャリブレーション (`cal_ok`、`RD_CAL` の値を表示)。
2. **UART-LOAD ウィンドウ (3 秒)**: この間に `LOAD` を受けると 4 KiB 以下の
   ユーザプログラムを 0x0000 に受け取って実行する (下記 5)。
3. ウィンドウが過ぎると microSD から起動イメージ (スーパブロック `RVSD`) を
   DDR3 へ読み込み、`a0=0, a1=DTB` で 0x8000_0000 へジャンプ (下記 6)。
4. SD が無い / 読めないときは UART ローダに戻る。

`LOAD` は 1 回だけ送ること (2 回送ると長さフィールドが壊れて `ERR`)。

### 5. ベアメタルのユーザプログラム (UART ウィンドウ経由)

```sh
cd eda/cpu_riscv_ddr3
make user_ddr3-load PORT=/dev/ttyUSB1      # DDR3 メモリテスト
make user_ethlb-load PORT=/dev/ttyUSB1     # Ethernet PHY ループバック自己テスト
make user_ethecho-load PORT=/dev/ttyUSB1   # Ethernet エコー (PC から tools/ethtest)
make user_mmutest-load PORT=/dev/ttyUSB1   # MMU / TLB フラッシュ自己テスト
```

`*-load` はリセット後 3 秒以内に `LOAD` を送る必要があるので、ボードを
リセット (または `make run` 直後) してから実行する。プログラムは
`eda/cpu_riscv_veryl/src/sw/user.ld` で 0x0000 始まり・4 KiB 以内。

### 6. Linux を microSD から起動

```sh
cd sim/linux
make sdimage BR_OUT=~/work/rv32linux_sf        # sd.img (fw_payload + riscv-veryl.dtb)
make sdcard  BR_OUT=~/work/rv32linux_sf SDDEV=/dev/sdX   # カードへ dd (デバイス名に注意)
```

カードを SOM のスロットに挿してリセットすると、bootrom が 16 MB 程度の
イメージを SPI モード (1 ビット) で DDR3 に読み込み (約 1 分)、OpenSBI →
Linux が起動して `riscv-veryl login:` が出る (root、パスワード無し)。
DTB (`sim/linux/riscv-veryl.dts`) には UART / CLINT / PLIC / EthMac の
ノードが入っている。

### 7. Linux を Ethernet で起動 (SD 不要、約 20 秒)

繰り返し試験向け。PC の NIC とボードを直結し、PC 側に IP を付けておく
(例 192.168.37.1/24)。

```sh
tools/eth-python-setup.sh                 # 初回のみ: CAP_NET_RAW 付き python を用意 (sudo setcap を 1 回)
cd eda/cpu_riscv_ddr3
make user_ethload-load PORT=/dev/ttyUSB1  # リセット後 3 秒以内: Ethernet ローダを UART で送る
cd ../..
tools/ethload <iface> sim/linux/sd.img    # raw Ethernet: 16 MB を約 9 s で転送、CRC 検証後にジャンプ
# または UDP (特権不要、スイッチ越しでも可):
python3 tools/ethload.py --udp 192.168.37.2   sim/linux/sd.img   # ボードの固定 IP へ (ボードが ARP に応答)
python3 tools/ethload.py --udp 192.168.2.255  sim/linux/sd.img   # サブネットブロードキャスト (IP 設定不要)
```

UDP ではボードは `ETHLOAD_IP` (既定 192.168.37.2、`user_ethload.c` の
`-DETHLOAD_IP=` で変更) 宛てと、ブロードキャスト宛てのデータグラムを受け、
送信元へ自分の IP から応答する。ホスト側の NIC アドレスが `noprefixroute`
付きだとそのサブネットへの経路が無く UDP がデフォルトゲートウェイへ出て
しまうので、`sudo ip route add 192.168.37.0/24 dev <nic>` を一度行うか、
`tools/ethload --udp --iface <nic> ...` (SO_BINDTODEVICE、CAP_NET_RAW 付き
python 経由) を使う。実測: LAN スイッチ越しに 16 MB を 7.1 s (2.29 MB/s)。

自動化: `tools/ethboot_repeat.sh <iface> sim/linux/sd.img <回数>` が
書込 → ローダ送信 → イメージ転送 → ログ採取をまとめて行い、
`ethboot_summary.txt` にクラッシュ数を集計する。

### 8. Linux 上でのネットワーク

```sh
ip link set eth0 up
ip addr add 192.168.37.2/24 dev eth0
ping 192.168.37.1
wget -O /dev/null http://192.168.37.1:8765/blob    # PC 側: python3 -m http.server 8765 --bind 192.168.37.1
```

PIO の MAC なので実効 200 KB/s 程度 (`doc/ethernet.md`)。

### 9. トラブルシューティング

- **DDR3 の cal_fail / memtest エラー**: `doc/ddr3_controller.md` §較正。
  wrapper のフォールバック値 (RD_SEL 44 / RD_LAT 12) は実測値。
- **ユーザプロセスの SIGILL/SIGSEGV**: 2026-09-12 までに MMU の 2 件
  (ウォーカとフラッシュの競合、合成後に TLB フラッシュが効かない) を修正
  済み。`make user_flushtest-load` と `make user_mmutest-load` で実機の
  TLB フラッシュを確認できる (`doc/ddr3_crash_investigation.md`)。
- **PR0004 で配線できない**: `-route_option 1` が入っているか、
  `ICACHE_PREFETCH=0` か、`TX_TRACE=0` かを確認。
- **UART の数値が 0x00 に化ける**: DDR3 の大量アクセスと同時に送信すると
  起きる。印字後に LSR.TEMT を待つ (`doc/ddr3_crash_investigation.md`)。
- **Ethernet が繋がらない**: `make user_ethlb-load` で PHY ループバックが
  通るか、`ethtool`/`ip -s link` で PC 側の rx_errors を確認。PHY は
  リセット後 `eth_phy_init` (Linux では phylib) が必要。
- 実機の前にシミュレーションで再現できる: フル RTL は
  `cd sim/linux && make linux DDR3=1 BR_OUT=...` (約 1 時間)、周辺と
  ドライバだけなら `cd sim/periph && make linux-eth BR_OUT=...` (約 80 秒、
  `doc/spike_periph_sim.md`)。

---

## English

How to synthesize the RV32IMAC core + the in-house DDR3 controller +
peripherals (UART / CLINT / PLIC / SPI microSD / Ethernet) for the Tang
Primer 20K (SOM + Dock) and run bare-metal programs and Linux (OpenSBI +
Sv32 Linux 5.15) on it.

### 1. Requirements

Hardware:

- Tang Primer 20K SOM + Dock (the DDR3 1 Gbit x16 and the microSD slot are
  on the SOM, the RJ45 with the RTL8201F RMII PHY is on the Dock)
- USB cable (the Dock's USB-C carries JTAG + UART through an FT2232; the
  UART is the second port, 115200 8N1)
- a microSD card (to boot Linux from SD)
- an Ethernet cable and a NIC on the PC (direct connection is fine) for the
  Ethernet loader

Software (copy `local.mk.example` to `local.mk` and set the paths):

| variable | what |
|---|---|
| `VERYL` | Veryl 0.20 or later (`cargo install veryl`) |
| `RISCV` | riscv64-unknown-elf GCC able to emit rv32imac / ilp32; needed for the bootrom and user programs |
| `GW_SH` | Gowin EDA 1.9.11.03 `gw_sh` (with GW2A-18C support) |
| `OPENFPGA_LOADER` | openFPGALoader (with `--board tangprimer20k`) |
| `SPIKE` | optional: riscv-isa-sim for the co-simulations |

The Linux image comes from a Buildroot 2023.02 build (`BR2_riscv_custom`,
RV32 IMAC, `BR2_RISCV_ABI_ILP32`, `BR2_TARGET_ROOTFS_INITRAMFS`,
`BR2_TARGET_OPENSBI_LINUX_PAYLOAD`); see `doc/linux_sim.md`. Adding the
Ethernet driver to the kernel: `doc/ethernet.md` (`tools/kernel_add_rveth.sh`).

### 2. Generate the RTL and synthesize

```sh
make build                      # Veryl -> SystemVerilog (target/)
cd eda/cpu_riscv_ddr3
make                            # synthesis + place & route (~2 min)
#   -> build/tangprimer20k/impl/pnr/cpu_riscv_ddr3.fs
```

- The bootrom (`src/sw/bootrom_ddr3.c`) is built automatically before
  synthesis and embedded as the BSRAM initial contents (needs the RISC-V GCC).
- `set_option -route_option 1` in `project.tcl` is required (the default
  router fails with PR0004 at CLS 91 %). Check timing (CPU 27 MHz, DDR3
  pclk 74.25 MHz, RMII 50 MHz) in `build/.../cpu_riscv_ddr3_tr_content.html`.
- Resources as of 2026-09: Logic 80 % / CLS 91 % / BSRAM 27/46.

### 3. Program the FPGA

```sh
cd eda/cpu_riscv_ddr3
make run        # to SRAM (lost at power-off)
make deploy     # to flash (loaded at power-on)
```

`make run` is `openFPGALoader --board tangprimer20k --write-sram <fs>`. With
several Gowin boards attached, identify the Primer 20K (GW2A) with
`openFPGALoader --detect` and select it with `--busdev-num <bus>:<dev>`
(the `/dev/ttyUSB*` numbering changes on re-enumeration; do not rely on it).

### 4. Boot sequence and UART

Open the UART (115200 8N1) and reset; the bootrom does, in order:

1. DDR3 initialisation + auto-calibration (prints `cal_ok` and `RD_CAL`).
2. **UART-LOAD window (3 s)**: a `LOAD` received in this window loads a
   user program of up to 4 KiB at 0x0000 and runs it (section 5).
3. After the window it reads the boot image (superblock `RVSD`) from the
   microSD into DDR3 and jumps to 0x8000_0000 with `a0=0, a1=DTB` (section 6).
4. Without a readable card it falls back to the UART loader.

Send `LOAD` exactly once (a second one corrupts the length field: `ERR`).

### 5. Bare-metal user programs (through the UART window)

```sh
cd eda/cpu_riscv_ddr3
make user_ddr3-load PORT=/dev/ttyUSB1      # DDR3 memory test
make user_ethlb-load PORT=/dev/ttyUSB1     # Ethernet PHY loopback self-test
make user_ethecho-load PORT=/dev/ttyUSB1   # Ethernet echo (tools/ethtest on the PC)
make user_mmutest-load PORT=/dev/ttyUSB1   # MMU / TLB flush self-test
```

`*-load` must send `LOAD` within 3 s of reset, so reset the board (or run
it right after `make run`) first. Programs link at 0x0000 with
`eda/cpu_riscv_veryl/src/sw/user.ld` and must fit in 4 KiB.

### 6. Boot Linux from microSD

```sh
cd sim/linux
make sdimage BR_OUT=~/work/rv32linux_sf        # sd.img (fw_payload + riscv-veryl.dtb)
make sdcard  BR_OUT=~/work/rv32linux_sf SDDEV=/dev/sdX   # dd to the card (check the device name!)
```

Insert the card into the SOM's slot and reset: the bootrom streams the
~16 MB image into DDR3 over 1-bit SPI (about a minute), then OpenSBI and
Linux boot to `riscv-veryl login:` (root, no password). The DTB
(`sim/linux/riscv-veryl.dts`) describes the UART, CLINT, PLIC and EthMac.

### 7. Boot Linux over Ethernet (no SD, ~20 s)

For repeated runs. Connect the PC NIC directly to the board and give the
NIC an address (e.g. 192.168.37.1/24).

```sh
tools/eth-python-setup.sh                 # once: a python with CAP_NET_RAW (one sudo setcap)
cd eda/cpu_riscv_ddr3
make user_ethload-load PORT=/dev/ttyUSB1  # within 3 s of reset: send the Ethernet loader over UART
cd ../..
tools/ethload <iface> sim/linux/sd.img    # raw Ethernet: 16 MB in ~9 s, CRC-verified, then jumps
# or UDP (no privileges, works across a switch):
python3 tools/ethload.py --udp 192.168.37.2   sim/linux/sd.img   # to the board's fixed IP (it answers ARP)
python3 tools/ethload.py --udp 192.168.2.255  sim/linux/sd.img   # subnet broadcast (no IP setup at all)
```

Over UDP the board accepts datagrams to `ETHLOAD_IP` (default 192.168.37.2,
`-DETHLOAD_IP=` in `user_ethload.c`) and to broadcast addresses, and
replies to the sender from its own IP. If the host NIC's address was added
with `noprefixroute` there is no connected route and UDP leaves through the
default gateway: add the route once (`sudo ip route add 192.168.37.0/24
dev <nic>`) or use `tools/ethload --udp --iface <nic> ...` (SO_BINDTODEVICE
through the CAP_NET_RAW python). Measured across a LAN switch: 16 MB in
7.1 s (2.29 MB/s).

Automation: `tools/ethboot_repeat.sh <iface> sim/linux/sd.img <N>` programs
the FPGA, sends the loader, streams the image, captures the log and tallies
crashes in `ethboot_summary.txt`.

### 8. Networking under Linux

```sh
ip link set eth0 up
ip addr add 192.168.37.2/24 dev eth0
ping 192.168.37.1
wget -O /dev/null http://192.168.37.1:8765/blob    # PC: python3 -m http.server 8765 --bind 192.168.37.1
```

The MAC is PIO, so expect ~200 KB/s (`doc/ethernet.md`).

### 9. Troubleshooting

- **DDR3 cal_fail / memtest errors**: see the calibration section of
  `doc/ddr3_controller.md`. The wrapper's fallback values (RD_SEL 44 /
  RD_LAT 12) are measured ones.
- **User-space SIGILL/SIGSEGV**: two MMU issues were fixed by 2026-09-12
  (walker vs. flush race; the synthesized TLB flush not taking effect).
  `make user_flushtest-load` / `make user_mmutest-load` check the TLB flush
  on the board (`doc/ddr3_crash_investigation.md`).
- **PR0004 routing failure**: make sure `-route_option 1`,
  `ICACHE_PREFETCH=0` and `TX_TRACE=0` are in effect.
- **UART digits turning into 0x00**: happens when printing while DDR3 is
  hammered; wait for LSR.TEMT after each byte
  (`doc/ddr3_crash_investigation.md`).
- **No Ethernet link**: run `make user_ethlb-load` (PHY loopback) and
  check the PC's rx_errors with `ip -s link`. The PHY needs
  `eth_phy_init` after reset (phylib does it under Linux).
- Reproduce in simulation before touching the board: full RTL with
  `cd sim/linux && make linux DDR3=1 BR_OUT=...` (~1 h), peripherals +
  driver only with `cd sim/periph && make linux-eth BR_OUT=...` (~80 s,
  `doc/spike_periph_sim.md`).

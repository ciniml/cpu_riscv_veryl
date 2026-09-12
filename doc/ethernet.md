# Ethernet (RMII MAC, PIO + FIFO) — design and verification plan

Goal: 100 Mbps Ethernet on the Tang Primer 20K Dock so that boot images
(OpenSBI + DTB + Linux, ~16 MB) can be loaded in seconds instead of
re-writing the microSD or streaming 25 minutes over the UART. Staged:

1. `EthMac` core attached to the CPU bus (this document).
2. A ≤ 4 KiB program loaded through the bootrom's UART window that drives
   the MAC and receives a boot image over raw Ethernet into DDR3, then
   jumps to it like the SD loader (`user_ethload`).
3. (later) the same loader folded into the bootrom, Linux driver.

## Board facts (Tang Primer 20K Dock)

- PHY in RMII mode, 2-bit data at 50 MHz. The 50 MHz reference clock is
  an *input* to the FPGA (`rmii_txclk`, pin A9): the PHY drives it. While
  the PHY is held in reset it stops the clock, so the PHY reset must be
  driven from the 27 MHz system domain, never from logic clocked by the
  RMII clock (fpga_samples `ethernet_audio` comment).
- Pins (LVCMOS33, from fpga_samples, all free in our `pins.cst`):
  txclk A9, rxd[0] F15, rxd[1] C9, crs_dv M6, txd[0] D16, txd[1] E14,
  txen E16, mdio F16, mdc F14, rstn F10.
- RMII end-of-frame: at 100 Mbps `CRS_DV` may toggle at 25 MHz once the
  carrier drops while data is still valid; a frame is over when `CRS_DV`
  has been low for two consecutive 50 MHz cycles.

## Core: `EthMac` (`src/eth_mac.veryl`)

Two clock domains: the CPU bus (`i_clk`, 27–31 MHz) and the RMII clock
(`i_phy_clk`, 50 MHz). All CPU-visible state lives in the bus domain; the
TX/RX engines live in the PHY domain; the only crossings are two
store-and-forward packet FIFOs and a few synchronised flags.

```
CPU bus ──BusIf slave──┬─ TX_DATA ──► PktFifo (2 KiB, bus→phy) ──► TX engine ──► RMII TXD/TXEN
                       ├─ RX_DATA ◄── PktFifo (2 KiB, phy→bus) ◄── RX engine ◄── RMII RXD/CRS_DV
                       ├─ MDIO bit-bang, PHY reset
                       └─ IRQ ──► PLIC source 2
```

`PktFifo` (`src/pkt_fifo.veryl`): dual-clock byte RAM (inferred as
dual-clock BSRAM) with gray-code pointers; TX 2 KiB, RX 8 KiB
(`RX_DEPTH_LOG2`, five maximum-size frames while the CPU is busy). The writer has a *tentative*
write pointer and publishes it to the reader only on `commit`; `abort`
rewinds it. A second, small dual-clock FIFO carries one record per
committed frame `{length[10:0], crc_ok}`. So a frame is never visible to
the other side until it is complete (store-and-forward), and an
overflowing or bad frame can be dropped by rewinding.

TX engine (PHY domain): pop a frame record, then emit preamble
(7 × 0x55, SFD 0xD5), the frame bytes as dibits LSB first, zero padding
to 60 bytes, the CRC-32 FCS (reflected poly 0xEDB88320, init/xor
0xFFFFFFFF, LSB first), then a 96-bit inter-frame gap.

RX engine (PHY domain): wait for `CRS_DV`, discard preamble dibits
(`01`), start on SFD (`11` after `01`s), assemble bytes, write them into
the RX `PktFifo`, run the CRC over everything received; at end of frame
(two low `CRS_DV` samples) commit `{length, crc_ok}` if the frame is
64..1518 bytes and fitted in the FIFO, otherwise abort and count the
error. Frames with a bad FCS are delivered *flagged*, not dropped, so
link quality is observable from software. No address filtering
(promiscuous); software checks the destination MAC.

### Register map (`ETH_BASE = 0xA000_9000`, new DMemDecoder slot)

| offset | name | access | bits |
|---|---|---|---|
| +0x00 | TX_DATA | W | push the bytes selected by `wstrb`, lane 0 first (SB..SW all work) |
| +0x04 | TX_CTRL | W | [10:0] frame length → commit; bit 31 = abort (discard pushed bytes) |
| +0x08 | TX_STATUS | R | [11:0] free bytes, [16] engine busy, [17] frame-record FIFO full, [31:24] frames sent |
| +0x0C | RX_STATUS | R | [10:0] head frame length, [15] frame available, [16] head frame FCS ok, [31:24] RX errors (bad FCS / overflow / runt) |
| +0x10 | RX_DATA | R | pops up to 4 bytes of the head frame, byte 0 in [7:0]; beyond the frame length returns 0 and pops nothing |
| +0x14 | RX_CTRL | W | 1 = release the head frame (skips any unread bytes) |
| +0x18 | MDIO | R/W | [0] MDC, [1] MDIO out, [2] MDIO output enable, [3] MDIO in (R), [4] PHY reset_n |
| +0x1C | IRQ | R/W | [0] enable RX-frame interrupt, [1] enable TX-done interrupt; reads [8] rx pending, [9] tx done pending (W1C) |
| +0x20 / +0x24 | DBG_CTRL / DBG_DATA | R/W | TX engine trace ring, only when `TX_TRACE=1` (default 0: reads 0) |
| +0x28 | MAC_LO | R/W | station MAC bytes 0..3 (byte 0 = first on the wire, in [7:0]) |
| +0x2C | MAC_HI | R/W | [15:0] station MAC bytes 4..5; [16] destination filter enable: only frames to the station MAC or to a multicast/broadcast address are stored (reset 0 = promiscuous, so the bare-metal loader/echo programs are unchanged) |

Bus convention as every peripheral: always ready, writes take effect at
the handshake, reads sample at the handshake and return `rvalid` the
next cycle (`RX_DATA` pops at the handshake).

Throughput: the CPU moves one word per store/load, so ~10 MB/s at
31 MHz, i.e. close to the 12.5 MB/s wire rate.

## Software

- `eda/cpu_riscv_veryl/src/sw/eth.h`: register helpers, `eth_send(buf, len)`,
  `eth_recv(buf, max)`, MDIO read of PHY status (link up).
- `user_ethload.c` (≤ 4 KiB, UART-loaded): boot-image loader over raw
  Ethernet **or UDP/IPv4** (added 2026-09-12). Raw: EtherType 0x88B5 (local
  experimental), message after the 14-byte header. UDP: port 7331; the board
  answers ARP for `ETHLOAD_IP` (default 192.168.37.2, MAC 02:52:56:45:54:48)
  and also accepts datagrams to a broadcast address (x.x.x.255 /
  255.255.255.255), replying from its own IP, so the host needs only an
  ordinary UDP socket (no CAP_NET_RAW) and the board can sit on a switched
  LAN instead of a direct cable. Same messages on both:
  `DATA{seq, addr, len, payload ≤ 1024}` → board writes to DDR3 and
  replies `ACK{seq}`; `END{entry, a1, crc32 of each segment}` → board
  verifies the CRC over DDR3, replies `DONE{ok}`, then `fence.i` and
  jumps with a0 = 0, a1 = dtb. Stop-and-wait with retransmit on timeout;
  Host: `tools/ethload.py IFACE sd.img` (raw, AF_PACKET, needs
  CAP_NET_RAW via `tools/ethload`) or `tools/ethload.py --udp <board-ip |
  x.x.x.255> sd.img` (UDP, plain python3); both read the RVSD `sd.img`.
  UDP chunk = 1440 B (1500-byte frames). Measured over the office LAN
  (host GbE NIC → switch → board): 16 MB in 7.1 s (2.29 MB/s), 0 resends,
  Linux to the login prompt. Pitfall: an address added with
  `noprefixroute` has no connected route, so unicast/broadcast to that
  subnet leaves via the default gateway — add the route once
  (`sudo ip route add 192.168.37.0/24 dev <nic>`) or use
  `--iface <nic>` through `tools/ethload` (SO_BINDTODEVICE).
- `user_ethecho.c`: reflects every received frame with source/dest MAC
  swapped and reports counters on the UART — the hardware test vehicle.

## Verification

Simulation (Verilator, `veryl test`):

1. `test_eth_mac_loopback`: `EthMac` with a SystemVerilog bus driver and
   the RMII TX pins looped back into the RX pins. Random frames
   (length 1..1518 incl. < 60 to exercise padding, random payload),
   pushed with mixed SB/SH/SW writes, read back with word reads incl.
   partial last words; checks length (padded), bytes, `crc_ok`. Also
   back-to-back frames, FIFO nearly full, abort, release-with-unread-bytes,
   and a second run with a non-integer clock ratio (PHY 50 MHz vs CPU
   27 MHz and 31 MHz) to stress the CDC.
2. `test_eth_mac_rx`: a testbench RMII *source* (not loopback) emitting
   preamble/SFD/data/FCS with the CRS_DV end-of-frame toggle, plus
   corrupted FCS, runt, oversize, junk without SFD, and a frame arriving
   while the FIFO is full — checks `crc_ok = 0`, error counters, no
   lock-up, and that the next good frame is delivered.
3. Golden CRC-32 in the testbench (software model), so the RTL CRC is
   checked against an independent implementation; the residue constant
   of the RX check is validated the same way.
4. `test_eth_system`: SimTop-level, the real Core running the echo
   program from BSRAM while the testbench plays host — validates the
   driver, the register semantics and the interrupt with real software.

Hardware (Primer 20K, direct cable to a PC NIC):

1. Link: MDIO status read + a LED on `link up`.
2. Echo: `user_ethecho` loaded through the UART window; `tools/ethtest.py`
   sends N randomised frames (random length 60..1518, random payload,
   sequence number) and verifies every echo byte-exact, reports loss,
   round-trip time and throughput; the board's RX error counter must
   stay 0. Run for minutes at full rate.
3. Image load end to end: `ethload.py` loads a known image, the board
   verifies the whole-segment CRC over DDR3 (an integrity check at 16 MB
   granularity), Linux boots to the shell; repeat boots double as a
   long-run data-integrity test.

## Hardware bring-up notes (2026-09-11/12)

- PHY: RTL8201F (ID 0x001CC816) at MDIO address 0. The Dock's PHY negotiates
  100BASE-TX full duplex against a PC NIC. `eth.h`'s MDIO read needs the
  two-bit turnaround (release, then the PHY drives 0) before the 16 data
  bits.
- A first transmitter used a byte register selected by a `case` on the
  dibit index and shared a case arm for the DATA/PAD states. It simulated
  correctly (Verilator, incl. the end-to-end `test_eth_system`) but on the
  GW2A the last byte of every frame was cleared to 0x00 between its 2nd
  and 3rd dibit while the state stayed DATA — visible on the wire as
  "high nibble 0, FCS computed over 0x00" (only frames whose last byte had
  a zero low nibble passed the NIC's FCS check). An on-chip trace of
  `{state, dibit, byte, txd, txen}` (registers +0x20/+0x24) showed it
  directly. The rewrite uses the same 2-bit shift-register structure as
  the FCS path, folds the CRC at byte-load time and pads by loading zeros;
  with it the PHY-loopback self-test (`user_ethlb`, BMCR loopback, all 256
  last-byte values x 10 lengths) passes with 0 failures.
- Verification vehicles on hardware: `user_ethlb` (PHY loopback, no host
  needed, run through the UART window) and `user_ethecho` + `tools/ethtest.py`
  (host raw socket, needs CAP_NET_RAW). The tester caps frames at 1514 bytes
  (NIC MTU) and reports mismatches per frame, losses by last-byte nibble,
  unmatched echoes and the NIC's rx_errors delta.
- The console binary transfer for Linux-side tools and the UART-window
  loader are unaffected by Ethernet; the Dock's RMII pins are separate.

## Measured (2026-09-12, bitstream 413ff903 = ethernet branch 61bc516)

- Echo (`tools/ethtest.py -n 2000`, 60..1514 B random, 8 in flight):
  1993 echoed byte-exact, 0 corrupted, NIC rx_errors +0, RTT
  0.18 / 0.57 / 7.25 ms (min/med/max). The 7 losses were RX-FIFO
  overflows while the echo program printed its per-frame diagnostics
  (board hwerr counter = 7); with a silent echo loop the FIFO keeps up.
- Image load (`tools/ethload.py sim/linux/sd.img`, 16,285,681 B in two
  segments, 1472-byte DATA frames, 4 in flight): 9.1 s transfer at
  1.8 MB/s with 0 retransmits, then the on-board CRC-32 over DDR3
  (a few seconds), DONE, jump. OpenSBI + Linux to the login prompt as
  from the SD card. The board's byte copy into DDR3 and the software CRC
  are the current limits, not the link.
- PHY: the FPGA reset pulse does not reset the RTL8201F; `EthMac` now
  holds the PHY reset for ~19 ms after configuration and every program
  calls `eth_phy_init()` (soft reset + auto-negotiation). Without this a
  PHY left in loopback by `user_ethlb` survived a reconfiguration.

## Linux driver (`sim/linux/drivers/rveth/`)

`rveth.c` is a small platform netdev driver for the MAC as it is (PIO, no
DMA), installed into a kernel tree with `tools/kernel_add_rveth.sh <kdir>`
(copies the driver, hooks `drivers/net/ethernet/{Kconfig,Makefile}`, sets
`CONFIG_RVETH=y`; `CONFIG_MDIO_BITBANG` is selected). Tested on 5.15.43
(the buildroot tree in `~/work/rv32linux_sf`, rebuilt with
`make linux-rebuild opensbi-rebuild`).

- RX: NAPI (`weight 16`). The RX interrupt is level ("frame available"),
  masked in the handler and re-enabled by `napi_complete_done`. Frames
  are popped word by word into an `NET_IP_ALIGN`ed skb; the copy repacks
  words with a carry so no misaligned store is issued (they trap and are
  emulated on this CPU). Bad-FCS frames are counted as `rx_crc_errors`,
  the hardware error counter as `rx_fifo_errors`.
- TX: the frame is pushed from `ndo_start_xmit` (same repacking), then
  `TX_CTRL = len`. When the FIFO cannot take another maximum-size frame the
  queue is stopped and the TX-done interrupt restarts it.
- MDIO: the `MDIO` register is driven through `mdio-bitbang`; the PHY is
  handled by phylib (RTL8201F driver on the Dock, `phy-mode = "rmii"`).
  `fixed-link` also works (no `mdio` child node).
- Address filter: the driver programs `MAC_LO/HI` and enables the filter
  unless `IFF_PROMISC`; multicast/broadcast always pass (no hash filter).
- DT node (`sim/linux/riscv-veryl.dts`): `compatible = "riscv-veryl,eth-mac"`,
  `reg = <0xa0009000 0x40>`, PLIC source 2, `local-mac-address`,
  `phy-handle` to `ethernet-phy@0` under `mdio`.

Verification:

- Verilator: `make linux-eth DDR3=1 BR_OUT=...` in `sim/linux` boots the
  same kernel on TopDdr3 with `sim/eth/rmii_host_model.sv` on the RMII
  pins (a host at 10.0.0.1 that answers ARP and ICMP echo) and
  `mdio_phy_model` (clause-22 PHY, RTL8201F ID, link up) on MDIO, then runs
  `input_eth.txt` (ip link/addr, `ping -c 3 10.0.0.1`; `+input_prompt="# "`
  holds each line until the shell prompt). Passes: 3/3 echo replies,
  rx 4 / tx 14 / errors 0 (2026-09-12). The run takes ~75 min of wall time
  (0.5 M cycle/s), which motivates doc/spike_periph_sim.md. The host model
  itself is unit-tested against EthMac in `test_eth_mac_loopback`.
- Board: Ethernet-loaded image (`sim/linux/sd.img` with the new kernel),
  `ping` both ways and `wget` of a 4 MiB blob from a host `python3 -m
  http.server`, md5-verified.

### Measured with Linux (2026-09-12, bitstream 9c30ae4b, kernel 5.15.43 #16)

- Boot: image loaded over Ethernet (`tools/ethload`, ~9 s), `rveth` probes at
  25 s, link up at `ifup`. `ping` board→host 5/5 (RTT 8–43 ms, busybox
  ping granularity), host→board 1400-byte pings 0 % loss, RTT ~5 ms.
- TCP receive: `wget` of a 4 MiB blob from a host `python3 -m http.server`
  takes 20–24 s (~200 KB/s), md5 exact. The CPU is the limit (`sys` ≈ 11 s
  per 4 MiB: PIO copy, checksum, TCP; write-through D-cache); the hardware
  still drops 140–170 frames per 4 MiB (`rx_fifo_errors`, host bursts at
  100 Mb/s versus the 8 KiB FIFO) which TCP recovers. With the 4 KiB FIFO
  the drops were 1074 per 4 MiB at the same throughput. Shrinking the
  receive window (`tcp_rmem`) to two segments removes the drops but
  costs throughput (35 s).
- Probe-time pitfall: phylib's `phy_device_create()` calls `request_module()`
  for the PHY ID; with `CONFIG_MODPROBE_PATH="/sbin/modprobe"` that spawns
  busybox modprobe at boot and cost **10.5 s** in `of_mdiobus_register`
  (measured with `initcall_debug`). `CONFIG_MODPROBE_PATH=""` (no loadable
  modules are used) brings the probe down to 0.22 s; it is in
  `~/work/rv32linux_sf/linux-size.fragment` together with `CONFIG_RVETH=y`
  and `CONFIG_MDIO_BITBANG=y`.
- Bit-banged MDIO costs (`/dev/mem` benchmark on the board): MMIO read
  21 / write 15 CPU ticks, `rdtime` 28 ticks, one 64-bit MDIO read 45 µs.
- Synthesis: Logic 80 % / CLS 91 % / BSRAM 27/46 with the 8 KiB RX FIFO;
  the default router fails (PR0004, 0 unrouted nets) and
  `set_option -route_option 1` (in `eda/cpu_riscv_ddr3/project.tcl`)
  routes it with CPU Fmax 36.3 MHz, pclk 88.4 MHz, RMII 87.5 MHz. The
  TX trace ring is off (`TX_TRACE=0`) to save CLS.
- Next for throughput: DMA (descriptor ring on `LineBusIf`) so the CPU
  stops copying and the FIFO stops overflowing; until then the numbers
  above are what PIO at 27 MHz gives.

## Resource budget

Primer 20K is at Logic 71 % / CLS 87 % / BSRAM 19/46 (main, dab92af).
The MAC is small (two 8-bit CRC engines, two FSMs, pointers) and the
FIFOs are BSRAM (2 × 2 KiB + records), so it should fit without
touching the caches.

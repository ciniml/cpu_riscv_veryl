#!/usr/bin/env python3
# Build a bootable SD image for the riscv-veryl DDR3 bootrom.
#
# The bootrom (eda/cpu_riscv_ddr3/src/sw/bootrom_ddr3.c) reads a superblock
# at block 0 describing one or more segments to stream into memory, then
# jumps to `entry` with a0 = 0 (hartid) and a1 = `a1` (the DTB address).
#
# Superblock (block 0, 512 bytes, little-endian), matching sdcard.h:
#   [0..3]   magic 'R','V','S','D'
#   [4..5]   version (u16, == 1)
#   [6..7]   nseg    (u16)
#   [8..11]  entry
#   [12..15] a1
#   [16..]   nseg x 16-byte descriptors: load, length, start_block, flags
#
# Segments are packed sequentially from block 1, each block-aligned.
#
# Example (OpenSBI fw_payload at DDR3 base, DTB higher up):
#   tools/mksdimage.py -o sd.img \
#       --entry 0x80000000 --a1 0x83f80000 \
#       --seg 0x80000000:fw_payload.bin \
#       --seg 0x83f80000:riscv-veryl.dtb
#
# Write to a card with:  sudo dd if=sd.img of=/dev/sdX bs=1M conv=fsync
# For the Verilator SD model, add --hex sd.hex (one byte per line).

import argparse
import struct
import sys

BLOCK = 512
MAGIC = b"RVSD"
MAX_SEG = 16


def parse_seg(s):
    if ":" not in s:
        sys.exit(f"--seg needs ADDR:FILE, got {s!r}")
    addr_s, path = s.split(":", 1)
    return int(addr_s, 0), path


def main():
    ap = argparse.ArgumentParser(description="build a riscv-veryl SD boot image")
    ap.add_argument("-o", "--out", required=True, help="raw image output path")
    ap.add_argument("--entry", required=True, help="jump target PC (e.g. 0x80000000)")
    ap.add_argument("--a1", default="0", help="value passed in a1 (e.g. DTB address)")
    ap.add_argument("--seg", action="append", default=[], metavar="ADDR:FILE",
                    help="a segment: load address and file (repeatable)")
    ap.add_argument("--hex", help="also emit a byte-per-line hex for the SD model")
    args = ap.parse_args()

    if not args.seg:
        sys.exit("need at least one --seg ADDR:FILE")
    if len(args.seg) > MAX_SEG:
        sys.exit(f"too many segments ({len(args.seg)} > {MAX_SEG})")

    entry = int(args.entry, 0)
    a1 = int(args.a1, 0)

    segs = []          # (load, data)
    for s in args.seg:
        addr, path = parse_seg(s)
        with open(path, "rb") as f:
            segs.append((addr, f.read()))

    # Lay out segment data from block 1, block-aligned.
    descriptors = []
    payload = bytearray()
    cur_block = 1
    for load, data in segs:
        nblk = (len(data) + BLOCK - 1) // BLOCK
        descriptors.append((load, len(data), cur_block, 0))
        payload += data
        payload += b"\x00" * (nblk * BLOCK - len(data))   # pad to block
        cur_block += nblk

    # Build the superblock.
    hdr = bytearray(BLOCK)
    hdr[0:4] = MAGIC
    struct.pack_into("<HH", hdr, 4, 1, len(segs))
    struct.pack_into("<II", hdr, 8, entry, a1)
    off = 16
    for (load, length, start, flags) in descriptors:
        struct.pack_into("<IIII", hdr, off, load, length, start, flags)
        off += 16

    image = bytes(hdr) + bytes(payload)
    with open(args.out, "wb") as f:
        f.write(image)

    print(f"wrote {args.out}: {len(image)} bytes, {len(segs)} segment(s), "
          f"entry=0x{entry:08x} a1=0x{a1:08x}")
    for (load, length, start, _f) in descriptors:
        print(f"  seg load=0x{load:08x} len={length} start_block={start}")

    if args.hex:
        with open(args.hex, "w") as f:
            f.write("".join(f"{b:02x}\n" for b in image))
        print(f"wrote {args.hex}: {len(image)} bytes (one per line)")


if __name__ == "__main__":
    main()

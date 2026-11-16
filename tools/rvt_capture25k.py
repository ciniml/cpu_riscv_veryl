#!/usr/bin/env python3
"""Raw RVT capture through the Tang Primer 25K easycdr_trace receiver.

The unmodified 25K bitstream (fpga_samples eda/easycdr_trace, tangprimer25k
742.5M) drops K codes other than K28.1/2/7 in its normal record capture, so
RVT's SYNC (K23.7) / TIME (K27.7) would be lost. Its raw mode ('R' 1) stores
every received word as {align, err, dout[9:0]} instead. This script arms one
raw capture ('S', the whole 16K-entry buffer, ~220 us of link time at
742.5 Mbps), dumps it ('D'), switches raw mode off again and writes the
bytes as "K xx" / "D xx" lines for tools/rvt_decode.py, with the K28.5
comma / K28.3 filler removed. Words with an 8b10b error are written as
"E xx" lines (rvt_decode.py treats them as a loss and resynchronises at the
next SYNC).

    tools/rvt_capture25k.py -p /dev/ttyUSB5 -o cap.kd
    tools/rvt_decode.py cap.kd
"""
import argparse
import sys
import time

import serial

K28_5, K28_3 = 0xBC, 0x7C


def cmd(ser, data, nreply, timeout=8.0):
    ser.write(bytes(data))
    out, t0 = b"", time.time()
    while len(out) < nreply and time.time() - t0 < timeout:
        out += ser.read(nreply - len(out))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", default="/dev/ttyUSB5")
    ap.add_argument("-b", "--baud", type=int, default=115200)
    ap.add_argument("--addr-bits", type=int, default=14, help="capture buffer entries = 2^n")
    ap.add_argument("-o", "--output", default="-")
    args = ap.parse_args()
    entries = 1 << args.addr_bits
    ser = serial.Serial(args.port, args.baud, timeout=0.1)
    ser.reset_input_buffer()
    if cmd(ser, b"Z", 1) != b"Z":
        sys.exit("no reply to 'Z' (is the 25K easycdr_trace bitstream loaded?)")
    try:
        if cmd(ser, [0x52, 1], 1) != b"R":
            sys.exit("raw mode not acknowledged")
        if cmd(ser, b"S", 1) != b"K":
            sys.exit("capture did not freeze")
        raw = cmd(ser, b"D", entries * 2, timeout=entries * 2 * 10 / args.baud + 5)
    finally:
        cmd(ser, [0x52, 0], 1)
    if len(raw) != entries * 2:
        sys.exit(f"short dump: {len(raw)}/{entries * 2} bytes")
    out = sys.stdout if args.output == "-" else open(args.output, "w")
    n = {"K": 0, "D": 0, "E": 0, "idle": 0, "unaligned": 0}
    for i in range(entries):
        hi, lo = raw[2 * i], raw[2 * i + 1]
        k, err, align = hi & 1, (hi >> 2) & 1, (hi >> 3) & 1
        if not align:
            n["unaligned"] += 1
            continue
        if err:
            n["E"] += 1
            out.write(f"E {lo:02x}\n")
            continue
        if k and lo in (K28_5, K28_3):
            n["idle"] += 1
            continue
        tag = "K" if k else "D"
        n[tag] += 1
        out.write(f"{tag} {lo:02x}\n")
    if out is not sys.stdout:
        out.close()
    print(f"[rvt_capture25k] {entries} words: data {n['D']} K {n['K']} errors {n['E']} "
          f"comma/idle {n['idle']} unaligned {n['unaligned']}", file=sys.stderr)


if __name__ == "__main__":
    main()

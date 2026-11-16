#!/usr/bin/env python3
"""ppm2png.py frame.ppm ...: convert ASCII PPM (P3) frames to PNG next to them."""
import struct
import sys
import zlib


def chunk(t, b):
    return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xFFFFFFFF)


for path in sys.argv[1:]:
    tok = open(path).read().split()
    if not tok or tok[0] != "P3":
        continue
    w, h = int(tok[1]), int(tok[2])
    px = bytes(int(v) for v in tok[4:4 + 3 * w * h])
    if len(px) < 3 * w * h:
        px += bytes(3 * w * h - len(px))          # incomplete last frame
    raw = b"".join(b"\0" + px[y * 3 * w:(y + 1) * 3 * w] for y in range(h))
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) \
        + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    open(path[:-4] + ".png", "wb").write(png)

#!/usr/bin/env python3
"""bin2hex.py in.bin out.hex WORDS: little-endian 32-bit words, one per line, zero padded."""
import sys

d = open(sys.argv[1], "rb").read()
d += bytes((-len(d)) % 4)
n = int(sys.argv[3])
w = [int.from_bytes(d[i:i + 4], "little") for i in range(0, len(d), 4)]
if len(w) > n:
    sys.exit(f"{sys.argv[1]}: {len(w)} words > {n}")
w += [0] * (n - len(w))
with open(sys.argv[2], "w") as f:
    f.writelines(f"{x:08x}\n" for x in w)

#!/usr/bin/env python3
"""Split a binary into the four byte-lane hex files `Memory` loads with
$readmemh (one byte per line, lane 0 = bits[7:0] of each word).

    bin2lanehex.py <input.bin> <output-prefix>

writes <prefix>_0.hex .. <prefix>_3.hex. The input is padded to a word
boundary. The harness passes the word offset inside RAM to $readmemh.
"""
import sys


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    data = open(sys.argv[1], "rb").read()
    pad = (-len(data)) % 4
    data += b"\0" * pad
    lanes = [[] for _ in range(4)]
    for i in range(0, len(data), 4):
        for lane in range(4):
            lanes[lane].append("%02x" % data[i + lane])
    for lane in range(4):
        with open("%s_%d.hex" % (sys.argv[2], lane), "w") as f:
            f.write("\n".join(lanes[lane]) + "\n")
    print("%s: %d words" % (sys.argv[1], len(data) // 4))
    return 0


if __name__ == "__main__":
    sys.exit(main())

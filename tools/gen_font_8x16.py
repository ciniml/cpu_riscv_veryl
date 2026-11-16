#!/usr/bin/env python3
"""8x16 font ROM for TextConsoleHd (256 glyphs x 16 rows, one byte per row,
bit 7 = leftmost pixel), written as $readmemh hex (4096 lines).

    tools/gen_font_8x16.py [psf] > font8x16.hex

Glyphs 0x20..0x7E and the box-drawing / shade characters below come from a
PSF1 console font with a Unicode table (default: Terminus 16,
/usr/share/consolefonts/Lat15-Terminus16.psf.gz, SIL Open Font License 1.1).
0x80..0x87: lower 1/8..8/8 blocks (vertical bars / graphs),
0x88..0x8F: left 1/8..8/8 blocks (horizontal bars), 0x90..: box drawing.
Other codes are blank.
"""
import gzip
import sys

BOX = {0x90: 0x2500, 0x91: 0x2502, 0x92: 0x250C, 0x93: 0x2510, 0x94: 0x2514, 0x95: 0x2518,
       0x96: 0x251C, 0x97: 0x2524, 0x98: 0x252C, 0x99: 0x2534, 0x9A: 0x253C,
       0x9B: 0x2591, 0x9C: 0x2592, 0x9D: 0x2593, 0x9E: 0x25B6, 0x9F: 0x25C0}


def load_psf1(path):
    d = gzip.open(path).read() if path.endswith(".gz") else open(path, "rb").read()
    assert d[:2] == b"\x36\x04", "PSF1 expected"
    mode, h = d[2], d[3]
    n = 512 if mode & 1 else 256
    glyphs = [d[4 + i * h:4 + (i + 1) * h] for i in range(n)]
    umap = {}
    if mode & 2:                      # unicode table: per glyph, u16 list terminated by 0xFFFF
        p, g = 4 + n * h, 0
        while g < n and p + 1 < len(d):
            u = d[p] | d[p + 1] << 8
            p += 2
            if u == 0xFFFF:
                g += 1
            elif u != 0xFFFE:
                umap.setdefault(u, g)
    return glyphs, umap, h


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/consolefonts/Lat15-Terminus16.psf.gz"
    glyphs, umap, h = load_psf1(path)
    assert h == 16
    rom = [bytes(16)] * 256
    for c in range(0x20, 0x7F):
        rom[c] = glyphs[umap.get(c, c)]
    for k in range(8):
        n = k + 1
        rom[0x80 + k] = bytes([0xFF if r >= 16 - 2 * n else 0 for r in range(16)])
        rom[0x88 + k] = bytes([(0xFF << (8 - n)) & 0xFF] * 16)
    for c, u in BOX.items():
        if u in umap:
            rom[c] = glyphs[umap[u]]
    for g in rom:
        for b in g:
            print(f"{b:02x}")


if __name__ == "__main__":
    main()

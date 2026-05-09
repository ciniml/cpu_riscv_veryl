#!/usr/bin/env python3
"""Convert dhepper/font8x8 (Public Domain) into the renderer's `.hex` format.

Source: ../../../../external/font8x8/font8x8_basic.h
Output: fonts_ascii.hex (next to this script)

The upstream stores each glyph row with **LSB = leftmost pixel** (so a row
byte `0x0C` paints columns 2 and 3 starting from the left). The renderer
expects **MSB = leftmost** (`font_rom_dout[7 - glyph_x]`), so each byte is
bit-reversed during conversion.

The output has 1024 lines (128 chars × 8 rows), one byte per line in
$readmemh-compatible hex with a trailing comment indicating the glyph
index and row, so a future hand-edit doesn't lose context.
"""

from __future__ import annotations

import re
from pathlib import Path

HERE = Path(__file__).parent
SRC  = HERE / ".." / ".." / ".." / ".." / "external" / "font8x8" / "font8x8_basic.h"
OUT  = HERE / "fonts_ascii.hex"

GLYPH_W = 8
GLYPH_H = 8
NUM_CHARS = 128


def bit_reverse_byte(b: int) -> int:
    r = 0
    for i in range(8):
        if b & (1 << i):
            r |= 1 << (7 - i)
    return r


GLYPH_RE = re.compile(
    r"\{\s*("
    r"0x[0-9a-fA-F]{2}\s*,\s*0x[0-9a-fA-F]{2}\s*,\s*0x[0-9a-fA-F]{2}\s*,\s*"
    r"0x[0-9a-fA-F]{2}\s*,\s*0x[0-9a-fA-F]{2}\s*,\s*0x[0-9a-fA-F]{2}\s*,\s*"
    r"0x[0-9a-fA-F]{2}\s*,\s*0x[0-9a-fA-F]{2}"
    r")\s*\}"
)


def parse_header(text: str) -> list[list[int]]:
    glyphs: list[list[int]] = []
    for m in GLYPH_RE.finditer(text):
        bytes_str = m.group(1)
        row_bytes = [int(tok.strip(), 16) for tok in bytes_str.split(",")]
        assert len(row_bytes) == GLYPH_H
        glyphs.append(row_bytes)
        if len(glyphs) == NUM_CHARS:
            break
    if len(glyphs) != NUM_CHARS:
        raise RuntimeError(
            f"expected {NUM_CHARS} glyphs in {SRC}, found {len(glyphs)}"
        )
    return glyphs


def main() -> None:
    src_text = SRC.read_text()
    glyphs = parse_header(src_text)

    lines: list[str] = []
    for ch_idx, glyph in enumerate(glyphs):
        ch = chr(ch_idx) if 0x20 <= ch_idx <= 0x7E else "."
        for row_idx, b in enumerate(glyph):
            r = bit_reverse_byte(b)
            lines.append(f"{r:02x}  // [{ch_idx:3d} '{ch}'] row {row_idx}")

    OUT.write_text("\n".join(lines) + "\n")
    print(f"wrote {len(lines)} bytes (= {NUM_CHARS} chars × {GLYPH_H} rows) -> {OUT}")


if __name__ == "__main__":
    main()

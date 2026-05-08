#!/usr/bin/env python3
"""Generate an 8x8 ASCII font ROM image for the text_console_renderer.

Output: fonts_ascii.hex
  - 1024 lines (128 chars * 8 rows)
  - Each line: one byte in $readmemh-compatible hex (no prefix), MSB = leftmost pixel
  - ASCII 0x00-0x1F: blank (control codes shown as space)
  - ASCII 0x20-0x7E: rendered from a TrueType font
  - ASCII 0x7F (DEL) and indices >= 0x80: blank

The font is rendered with PIL at 8x8 px. We try a few common monospace fonts
in order; if none are found, we fall back to PIL's built-in default font
(which yields a usable but plain bitmap).
"""

from __future__ import annotations

import os
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

OUT_PATH = Path(__file__).parent / "fonts_ascii.hex"

GLYPH_W = 8
GLYPH_H = 8
NUM_CHARS = 128

CANDIDATE_FONTS = [
    # Common Linux monospace fonts (Debian/Ubuntu)
    ("/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf", 9),
    ("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", 9),
    ("/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf", 9),
    ("/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf", 9),
    # macOS
    ("/System/Library/Fonts/Menlo.ttc", 9),
    # Windows
    ("C:/Windows/Fonts/consola.ttf", 9),
]


def load_font() -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    for path, size in CANDIDATE_FONTS:
        if os.path.exists(path):
            print(f"using font: {path} @ {size}px")
            return ImageFont.truetype(path, size)
    print("no candidate truetype font found, falling back to PIL default")
    return ImageFont.load_default()


def render_char(font, ch: str) -> bytes:
    """Render a single character into an 8x8 1-bit bitmap and pack into 8 bytes.

    Bit layout (per row): MSB = leftmost pixel.
    """
    img = Image.new("L", (GLYPH_W, GLYPH_H), color=0)
    draw = ImageDraw.Draw(img)
    # We center the glyph by measuring its bounding box and offsetting.
    try:
        bbox = font.getbbox(ch)
    except Exception:
        bbox = (0, 0, GLYPH_W, GLYPH_H)
    text_w = bbox[2] - bbox[0]
    text_h = bbox[3] - bbox[1]
    ox = (GLYPH_W - text_w) // 2 - bbox[0]
    oy = (GLYPH_H - text_h) // 2 - bbox[1]
    draw.text((ox, oy), ch, fill=255, font=font)

    out = bytearray(GLYPH_H)
    for y in range(GLYPH_H):
        b = 0
        for x in range(GLYPH_W):
            if img.getpixel((x, y)) >= 128:
                b |= 1 << (7 - x)  # MSB = leftmost
        out[y] = b
    return bytes(out)


def main():
    font = load_font()
    rows: list[int] = []
    for code in range(NUM_CHARS):
        if 0x20 <= code <= 0x7E:
            glyph = render_char(font, chr(code))
        else:
            glyph = bytes(GLYPH_H)  # blank for control / non-ASCII
        rows.extend(glyph)

    assert len(rows) == NUM_CHARS * GLYPH_H

    with open(OUT_PATH, "w") as f:
        for i, b in enumerate(rows):
            ch_idx = i // GLYPH_H
            row_idx = i % GLYPH_H
            ch = chr(ch_idx) if 0x20 <= ch_idx <= 0x7E else "."
            f.write(f"{b:02x}  // [{ch_idx:3d} '{ch}'] row {row_idx}\n")

    print(f"wrote {len(rows)} bytes -> {OUT_PATH}")


if __name__ == "__main__":
    main()

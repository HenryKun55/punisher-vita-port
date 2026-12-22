#!/usr/bin/env python3
"""Screenshots of a QA run -> PNGs and one contact sheet.

usage: contact_sheet.py <dir> [sheet.png]

Every *.bmp in <dir> (the game's screenshots) becomes a PNG at half size (the
BMP is removed), then all the PNGs are tiled, in the order of their names, into
<dir>/contact_sheet.png (or the given path), each with its name under it.
Needs Pillow.
"""
import math
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageStat

TILE_W, TILE_H, LABEL_H, COLS = 320, 240, 18, 4


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    d = Path(sys.argv[1])
    sheet_path = Path(sys.argv[2]) if len(sys.argv) > 2 else d / "contact_sheet.png"
    for bmp in sorted(d.glob("*.bmp")):
        im = Image.open(bmp).convert("RGB")
        im = im.resize((max(1, im.width // 2), max(1, im.height // 2)), Image.BILINEAR)
        im.save(bmp.with_suffix(".png"))
        bmp.unlink()
    shots = sorted(p for p in d.glob("*.png") if p.resolve() != sheet_path.resolve())
    if not shots:
        print("contact sheet: no screenshots in", d)
        return 1
    cols = min(COLS, len(shots))
    rows = math.ceil(len(shots) / cols)
    sheet = Image.new("RGB", (cols * TILE_W, rows * (TILE_H + LABEL_H)), (32, 32, 32))
    draw = ImageDraw.Draw(sheet)
    for i, p in enumerate(shots):
        im = Image.open(p).convert("RGB")
        # A black or single-colour shot is worth flagging: the window did not render.
        flat = max(ImageStat.Stat(im).stddev) < 2.0
        im.thumbnail((TILE_W, TILE_H))
        x, y = (i % cols) * TILE_W, (i // cols) * (TILE_H + LABEL_H)
        sheet.paste(im, (x + (TILE_W - im.width) // 2, y))
        draw.text((x + 4, y + TILE_H + 3), p.stem + ("  (flat!)" if flat else ""),
                  fill=(255, 96, 96) if flat else (230, 230, 230))
    sheet.save(sheet_path)
    print(f"contact sheet: {len(shots)} shots -> {sheet_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

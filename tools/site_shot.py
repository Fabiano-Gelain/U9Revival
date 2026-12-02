"""Convert in-game captures (Shift+Scroll Lock, <game>/u9r_shots/*.bmp) into site/img JPEGs.

usage: python tools/site_shot.py <shot number or .bmp path> <name> [--keep-top] [--width N]

The top 230 px of a 1440p capture are cropped by default: the frame-stats overlay (Shift+Insert)
sits there (0..265 x 0..225 at 2560x1440). --sides crops 270 px from both sides instead, for
pictures whose subject reaches the top (open books, the world map). --keep-top keeps the full frame.
Scales with the size.
"""
import argparse
import os
from PIL import Image

SHOTS = r"C:\Program Files (x86)\Steam\steamapps\common\Ultima IX\u9r_shots"
OUT = os.path.join(os.path.dirname(__file__), "..", "site", "img")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("shot")
    ap.add_argument("name")
    ap.add_argument("--keep-top", action="store_true")
    ap.add_argument("--sides", action="store_true")
    ap.add_argument("--width", type=int, default=1600)
    a = ap.parse_args()
    src = a.shot if a.shot.lower().endswith(".bmp") else os.path.join(SHOTS, f"d3d11_{int(a.shot):02d}.bmp")
    im = Image.open(src).convert("RGB")
    w, h = im.size
    if a.sides:
        m = round(270 * h / 1440)
        im = im.crop((m, 0, w - m, h))
    elif not a.keep_top:
        im = im.crop((0, round(230 * h / 1440), w, h))
    im = im.resize((a.width, round(im.height * a.width / im.width)), Image.LANCZOS)
    dst = os.path.join(OUT, a.name + ".jpg")
    im.save(dst, quality=84, optimize=True, progressive=True)
    print(f"{dst}: {im.width}x{im.height}, {os.path.getsize(dst) // 1024} KB")


if __name__ == "__main__":
    main()

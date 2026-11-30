"""Generates src/launcher/u9revival.ico: the header's dusk landscape in a rounded square with a gold
"U9" monogram. Sizes 16/24 drop the monogram, which is unreadable there.

python tools/make_icon.py
"""
import math
import os

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'src', 'launcher', 'u9revival.ico')
FONT = os.path.join(os.environ.get('WINDIR', r'C:\Windows'), 'Fonts', 'georgiab.ttf')


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def ridge(u, seed):
    return 0.5 + 0.22 * math.sin(u * 5.1 + seed) + 0.14 * math.sin(u * 11.7 + seed * 2.3)


def draw(size, monogram):
    s = size * 4  # supersampled, filtered down at the end
    img = Image.new('RGBA', (s, s))
    sky = Image.new('RGB', (s, s))
    px = sky.load()
    top, mid, low = (9, 12, 30), (52, 36, 78), (196, 112, 58)
    horizon = 0.70
    for y in range(s):
        v = y / s
        c = lerp(top, mid, v / 0.45) if v < 0.45 else lerp(mid, low, min(1.0, (v - 0.45) / (horizon - 0.45)))
        for x in range(s):
            px[x, y] = c
    d = ImageDraw.Draw(sky, 'RGBA')
    sun = (s * 0.80, s * horizon)
    for i in range(10, 0, -1):
        r = s * 0.045 * i
        d.ellipse([sun[0] - r, sun[1] - r, sun[0] + r, sun[1] + r], fill=(255, 170, 90, 14))
    r = s * 0.10
    d.ellipse([sun[0] - r, sun[1] - r, sun[0] + r, sun[1] + r], fill=(255, 226, 170, 255))
    for base, amp, seed, col in ((0.78, 0.16, 1.3, (70, 46, 80)), (0.90, 0.16, 9.1, (18, 16, 26))):
        pts = [(x, s * (base - amp * ridge(x / s, seed))) for x in range(0, s + 1, 4)]
        d.polygon(pts + [(s, s), (0, s)], fill=col)
    if monogram:
        f = ImageFont.truetype(FONT, int(s * 0.46))
        text = 'U9'
        box = d.textbbox((0, 0), text, font=f)
        tx = (s - (box[2] - box[0])) / 2 - box[0]
        ty = s * 0.37 - (box[3] - box[1]) / 2 - box[1]
        shadow = Image.new('RGBA', (s, s))
        ImageDraw.Draw(shadow).text((tx + s * 0.012, ty + s * 0.02), text, font=f, fill=(0, 0, 0, 170))
        sky.paste(shadow.filter(ImageFilter.GaussianBlur(s * 0.015)), (0, 0), shadow.filter(ImageFilter.GaussianBlur(s * 0.015)))
        d = ImageDraw.Draw(sky, 'RGBA')
        d.text((tx, ty), text, font=f, fill=(246, 214, 140, 255))
    mask = Image.new('L', (s, s))
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, s - 1, s - 1], radius=s * 0.2, fill=255)
    img.paste(sky, (0, 0), mask)
    # Thin gold rim so the shape reads on dark taskbars.
    ImageDraw.Draw(img).rounded_rectangle([s * 0.01, s * 0.01, s * 0.99, s * 0.99], radius=s * 0.2,
                                          outline=(214, 165, 80, 200), width=max(4, int(s * 0.02)))
    return img.resize((size, size), Image.LANCZOS)


def main():
    sizes = [16, 24, 32, 48, 64, 128, 256]
    frames = [draw(n, n >= 32) for n in sizes]
    frames[-1].save(OUT, format='ICO', sizes=[(n, n) for n in sizes], append_images=frames[:-1])
    print('wrote', OUT)


if __name__ == '__main__':
    main()

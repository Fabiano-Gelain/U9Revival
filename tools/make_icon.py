"""Generates the launcher's baked art in the Launcher 2 look (RE_NOTES "Launcher 2 design"):
src/launcher/u9revival.ico (the old launcher's leather, a gold frame and an "R" in the Avatar font,
flat gold; one drawing for every size, 16 px included) and src/launcher/title.png ("U9 Revival" in the
Avatar font, flat gold, no outline or chrome).

The Avatar font (C.J. Ellsworth, 1997) carries no license and its OS/2 fsType is Restricted
License embedding, so only these renderings ship, never the font (RE_NOTES "Launcher look").
Run on a machine with the font installed:

python tools/make_icon.py [preview.png]
"""
import os
import random

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'src', 'launcher', 'u9revival.ico')
TITLE_OUT = os.path.join(ROOT, 'src', 'launcher', 'title.png')
TITLE_EM = 276  # sharp up to 300 % display scale; the launcher scales it down (art.cpp kTitleEm)
WINDIR = os.environ.get('WINDIR', r'C:\Windows')
AVATAR = [os.path.join(os.environ.get('LOCALAPPDATA', ''), 'Microsoft', 'Windows', 'Fonts', 'Avatar.ttf'),
          os.path.join(WINDIR, 'Fonts', 'Avatar.ttf')]

# Same leather as the launcher background (art.cpp kLeather: 30 % dark, 15 % light, else mid).
LEATHER = [(28, 14, 14), (36, 19, 17), (44, 24, 20)]
GOLD = (232, 178, 74)
GOLD_DK = (150, 90, 20)
GOLD_LT = (255, 220, 110)
EDGE = (18, 8, 6)


def avatar(size):
    path = next((f for f in AVATAR if os.path.exists(f)), None)
    if not path:
        raise SystemExit('Avatar.ttf is not installed; the icon and title art need it')
    return ImageFont.truetype(path, size)


def leather(size, pixel):
    rnd = random.Random(size)
    n = (size + pixel - 1) // pixel
    img = Image.new('RGB', (n, n))
    p = img.load()
    for y in range(n):
        for x in range(n):
            r = rnd.random()
            p[x, y] = LEATHER[0] if r < 0.3 else LEATHER[2] if r > 0.85 else LEATHER[1]
    return img.resize((n * pixel, n * pixel), Image.NEAREST).crop((0, 0, size, size))


def icon(size):
    img = leather(size, max(2, size // 64)).convert('RGBA')
    d = ImageDraw.Draw(img)
    w = max(2, size // 40)
    rings = [EDGE] + ([GOLD_DK] if w > 2 else []) + [GOLD] * max(1, w - 2) + [GOLD_LT]
    for i, c in enumerate(rings):
        d.rectangle([i, i, size - 1 - i, size - 1 - i], outline=c)
    inner = len(rings)
    # Largest "R" that leaves a 30 % margin inside the frame (2 px below 48 px, where it must stay legible).
    margin = size * 0.30 if size >= 48 else 2
    em = int(size * 0.78)
    f = avatar(em)
    while em > 8:
        l, t, r, b = f.getbbox('R')
        if r - l <= size - 2 * inner - margin and b - t <= size - 2 * inner - margin:
            break
        em -= 1
        f = avatar(em)
    l, t, r, b = f.getbbox('R')
    x, y = (size - (r - l)) // 2 - l, (size - (b - t)) // 2 - t
    sh = max(1, size // 64)
    d.text((x + sh, y + sh), 'R', font=f, fill=EDGE)
    d.text((x, y), 'R', font=f, fill=GOLD, stroke_width=max(0, size // 128), stroke_fill=EDGE)
    return img


def title(text, em):
    f = avatar(em)
    l, t, r, b = f.getbbox(text)
    pad = max(2, em // 40)
    img = Image.new('RGBA', (r - l + 2 * pad, b - t + 2 * pad), (0, 0, 0, 0))
    ImageDraw.Draw(img).text((pad - l, pad - t), text, font=f, fill=GOLD)
    return img


def main():
    sizes = [16, 24, 32, 48, 64, 128, 256]
    frames = [icon(n) for n in sizes]
    frames[-1].save(OUT, format='ICO', sizes=[(n, n) for n in sizes], append_images=frames[:-1])
    print('wrote', OUT)
    title('U9 Revival', TITLE_EM).save(TITLE_OUT, optimize=True)
    print('wrote', TITLE_OUT)
    preview = Image.new('RGBA', (sum(sizes) + 8 * len(sizes), 256), (40, 40, 40, 255))
    x = 0
    for f in frames:
        preview.alpha_composite(f, (x, 0))
        x += f.width + 8
    return preview


if __name__ == '__main__':
    import sys
    pv = main()
    if len(sys.argv) > 1:
        pv.save(sys.argv[1])

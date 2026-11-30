"""Generates the launcher's baked art: src/launcher/title.png (the "U9 Revival" chrome title) and
src/launcher/u9revival.ico, in the launcher's 1999 pixel-art style (art.cpp): purple
ordered-dither sky, a broken column, dark ground, gold frame, and a chrome monogram in the Avatar font
(Georgia Bold when it is not installed), "U9:R" centered. Sizes 16/24 drop the monogram, which is
unreadable there.

The Avatar font (C.J. Ellsworth, 1997) carries no license and its OS/2 fsType is Restricted
License embedding, so only these renderings ship, never the font (RE_NOTES "Launcher look").
Run on a machine with the font installed:

python tools/make_icon.py
"""
import os

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'src', 'launcher', 'u9revival.ico')
TITLE_OUT = os.path.join(ROOT, 'src', 'launcher', 'title.png')
TITLE_EM = 276  # 92 px at 96 dpi x 3: sharp up to 300 % display scale, the launcher scales it down
WINDIR = os.environ.get('WINDIR', r'C:\Windows')
AVATAR = [os.path.join(os.environ.get('LOCALAPPDATA', ''), 'Microsoft', 'Windows', 'Fonts', 'Avatar.ttf'),
          os.path.join(WINDIR, 'Fonts', 'Avatar.ttf')]
FALLBACK = os.path.join(WINDIR, 'Fonts', 'georgiab.ttf')
MONOGRAM = 'U9:R'  # U9 Revival (user 2026-11-30)

SKY = [(24, 8, 52), (40, 12, 76), (60, 16, 100), (84, 22, 122), (110, 30, 140), (138, 40, 156), (166, 56, 170),
       (196, 84, 190)]
STONE = [(40, 14, 36), (74, 32, 60), (118, 70, 98), (176, 130, 150)]
GROUND = [(26, 6, 22), (44, 10, 34), (66, 18, 46)]
GOLD = [(70, 32, 6), (150, 90, 20), (222, 160, 50), (255, 220, 110)]
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def ramp(r, t, x, y):
    f = max(0.0, min(0.9999, t)) * (len(r) - 1)
    i = int(f)
    return r[min(i + 1, len(r) - 1)] if (f - i) * 16 > BAYER[y % 4][x % 4] + 0.5 else r[i]


def scene(n):
    """Pixel art at n x n (art pixels)."""
    img = Image.new('RGB', (n, n))
    p = img.load()
    ground = int(n * 0.80)
    for y in range(n):
        for x in range(n):
            p[x, y] = ramp(SKY, (y / ground) ** 0.9, x, y)
    for x in range(n):  # ground with a lit crest
        g = ground + (1 if (x // max(2, n // 10)) % 2 else 0)
        for y in range(g, n):
            p[x, y] = GROUND[1] if y < g + max(1, n // 32) else GROUND[0]
        p[x, g] = GROUND[2]
    # broken column on the right: three tones lit from the left, outline, plinth
    cw = max(3, n // 7)
    x0 = n - cw - max(2, n // 7)
    top = int(n * 0.30)
    for y in range(top, ground):
        for x in range(x0, x0 + cw):
            k = (x - x0) / max(1, cw - 1)
            p[x, y] = STONE[1] if k < 0.35 else STONE[2] if k < 0.75 else STONE[3]
    if n >= 32:
        for i, x in enumerate(range(x0, x0 + cw)):  # jagged top
            for y in range(top - (i * 7 % 3), top):
                p[x, y] = STONE[2]
        d = ImageDraw.Draw(img)
        d.line([x0 - 1, top - 2, x0 - 1, ground], fill=STONE[0])
        d.line([x0 + cw, top - 2, x0 + cw, ground], fill=STONE[0])
        d.rectangle([x0 - 2, ground - max(1, n // 40), x0 + cw + 1, ground], fill=STONE[2])
    # gold frame
    d = ImageDraw.Draw(img)
    frame = [GOLD[0], GOLD[3], GOLD[1]] if n >= 32 else [GOLD[2]]
    for i, c in enumerate(frame):
        d.rectangle([i, i, n - 1 - i, n - 1 - i], outline=c)
    return img


def chrome(text, size):
    path = next((f for f in AVATAR if os.path.exists(f)), FALLBACK)
    sup = 4
    f = ImageFont.truetype(path, size * sup)
    box = ImageDraw.Draw(Image.new('L', (1, 1))).textbbox((0, 0), text, font=f)
    pad = size * sup // 4
    w, h = box[2] - box[0] + pad * 2, box[3] - box[1] + pad * 2
    m = Image.new('L', (w, h))
    ImageDraw.Draw(m).text((pad - box[0], pad - box[1]), text, font=f, fill=255)
    stops = [(0, (255, 255, 255)), (0.3, (180, 200, 240)), (0.5, (70, 40, 130)), (0.54, (255, 235, 255)),
             (0.76, (210, 120, 220)), (1, (255, 225, 250))]
    col = Image.new('RGB', (1, h - 2 * pad))
    cp = col.load()
    for y in range(h - 2 * pad):
        t = y / max(1, h - 2 * pad - 1)
        for i in range(len(stops) - 1):
            if stops[i][0] <= t <= stops[i + 1][0]:
                u = (t - stops[i][0]) / (stops[i + 1][0] - stops[i][0])
                cp[0, y] = tuple(int(stops[i][1][k] + (stops[i + 1][1][k] - stops[i][1][k]) * u) for k in range(3))
                break
    body = Image.new('RGB', (w, h), (255, 255, 255))
    body.paste(col.resize((w, h - 2 * pad)), (0, pad))
    e = max(1, size * sup // 40)
    body.paste((255, 255, 255), (0, 0), ImageChops.subtract(m, m.transform(m.size, Image.AFFINE, (1, 0, e, 0, 1, e))))
    body.paste((50, 20, 80), (0, 0), ImageChops.subtract(m, m.transform(m.size, Image.AFFINE, (1, 0, -e, 0, 1, -e))))
    r = max(3, size * sup // 22) | 1
    outline = m.filter(ImageFilter.MaxFilter(r))
    out = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    out.paste((10, 0, 20, 255), (0, 0), outline.transform(outline.size, Image.AFFINE, (1, 0, -e, 0, 1, -e)))
    out.paste((28, 6, 48, 255), (0, 0), outline)
    out.paste(body, (0, 0), m)
    return out.resize((w // sup, h // sup), Image.LANCZOS)


def title(text, em):
    """Chrome title as in the launcher: 6-stop gradient over the ink box, bevel em/60, outline radius
    em/40, drop shadow (em/40, em*3/100); 2x supersampled."""
    sup = 2
    path = next((f for f in AVATAR if os.path.exists(f)), None)
    if not path:
        raise SystemExit('Avatar.ttf is not installed; the title art needs it')
    f = ImageFont.truetype(path, em * sup)
    box = ImageDraw.Draw(Image.new('L', (1, 1))).textbbox((0, 0), text, font=f)
    pad = em * sup // 4
    w, h = box[2] - box[0] + pad * 2, box[3] - box[1] + pad * 2
    m = Image.new('L', (w, h))
    ImageDraw.Draw(m).text((pad - box[0], pad - box[1]), text, font=f, fill=255)
    stops = [(0, (255, 255, 255)), (0.3, (180, 200, 240)), (0.5, (70, 40, 130)), (0.54, (255, 235, 255)),
             (0.76, (210, 120, 220)), (1, (255, 225, 250))]
    ink = h - 2 * pad
    col = Image.new('RGB', (1, ink))
    cp = col.load()
    for y in range(ink):
        t = y / max(1, ink - 1)
        for i in range(len(stops) - 1):
            if stops[i][0] <= t <= stops[i + 1][0]:
                u = (t - stops[i][0]) / (stops[i + 1][0] - stops[i][0])
                cp[0, y] = tuple(int(stops[i][1][k] + (stops[i + 1][1][k] - stops[i][1][k]) * u) for k in range(3))
                break
    body = Image.new('RGB', (w, h), (255, 255, 255))
    body.paste(col.resize((w, ink)), (0, pad))
    e = max(1, em * sup // 60)
    body.paste((255, 255, 255), (0, 0), ImageChops.subtract(m, m.transform(m.size, Image.AFFINE, (1, 0, e, 0, 1, e))))
    body.paste((50, 20, 80), (0, 0), ImageChops.subtract(m, m.transform(m.size, Image.AFFINE, (1, 0, -e, 0, 1, -e))))
    r = max(1, em * sup * 5 // 200)
    outline = m.filter(ImageFilter.MaxFilter(2 * r + 1))
    dx, dy = em * sup * 5 // 200, em * sup * 6 // 200
    out = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    out.paste((10, 0, 20, 255), (0, 0), outline.transform(outline.size, Image.AFFINE, (1, 0, -dx, 0, 1, -dy)))
    out.paste((28, 6, 48, 255), (0, 0), outline)
    out.paste(body, (0, 0), m)
    return out.resize((w // sup, h // sup), Image.LANCZOS)


def draw(size, monogram):
    pixel = max(1, size // 64)  # 256 -> 4x, 128 -> 2x art pixels
    img = scene(size // pixel).resize((size, size), Image.NEAREST).convert('RGBA')
    if monogram:
        # Largest size whose ink fits 84% of the icon width, centered.
        em = int(size * 0.5)
        t = chrome(MONOGRAM, em)
        while t.width > size * 0.84 + t.height * 0.25 and em > 4:
            em -= 1
            t = chrome(MONOGRAM, em)
        img.alpha_composite(t, ((size - t.width) // 2, (size - t.height) // 2))
    return img


def main():
    sizes = [16, 24, 32, 48, 64, 128, 256]
    frames = [draw(n, n >= 32) for n in sizes]
    frames[-1].save(OUT, format='ICO', sizes=[(n, n) for n in sizes], append_images=frames[:-1])
    title('U9 Revival', TITLE_EM).save(TITLE_OUT, optimize=True)
    print('wrote', TITLE_OUT)
    preview = Image.new('RGBA', (sum(sizes) + 8 * len(sizes), 256), (40, 40, 40, 255))
    x = 0
    for f in frames:
        preview.alpha_composite(f, (x, 0))
        x += f.width + 8
    print('wrote', OUT)
    return preview


if __name__ == '__main__':
    import sys
    pv = main()
    if len(sys.argv) > 1:
        pv.save(sys.argv[1])

"""Magenta area per screenshot (terrain "default" placeholder): python tools/shots.py <dir with *.bmp>"""
import os
import struct
import sys

import numpy as np


def load_bmp(path):
    d = open(path, 'rb').read()
    off, = struct.unpack_from('<I', d, 10)
    w, h = struct.unpack_from('<ii', d, 18)
    bpp, = struct.unpack_from('<H', d, 28)
    stride = (w * bpp // 8 + 3) & ~3
    img = np.frombuffer(d, np.uint8, stride * abs(h), off).reshape(abs(h), stride)[:, :w * bpp // 8]
    img = img.reshape(abs(h), w, bpp // 8)[:, :, :3][:, :, ::-1]  # BGR(A) -> RGB
    return img[::-1] if h > 0 else img


def magenta(img):
    r, g, b = (img[:, :, i].astype(int) for i in range(3))
    return float(np.mean((r > 180) & (b > 180) & (g < 110)))


d = sys.argv[1]
files = sorted((f for f in os.listdir(d) if f.lower().endswith('.bmp')), key=lambda f: int(''.join(c for c in f if c.isdigit()) or 0))
for f in files:
    print(f'{f}: magenta {100 * magenta(load_bmp(os.path.join(d, f))):.2f}%')

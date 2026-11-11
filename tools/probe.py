"""Finds flickering pixels in a FrameProbe capture and lists the triangles covering them.

python tools/probe.py <u9r_probe_N.bin> [max_spots]

Capture: [Debug] FrameProbe=1, FrameDumpFrames=N; hold the camera still and press F10.
Per spot it prints, for each frame, the 3D triangles covering the pixel centre in draw order with
their Voodoo W depth (16-bit, smaller = nearer) and the winner of the depth test (alpha test and
chroma key are not simulated: textures are not in the capture).
"""
import struct
import sys
from collections import Counter

GAME = r'C:\Program Files (x86)\Steam\steamapps\common\Ultima IX'
TRI = struct.Struct('<II8BII9f')
CMP = ['never', 'less', 'equal', 'lequal', 'greater', 'notequal', 'gequal', 'always']


def load(path):
    d = open(path, 'rb').read()
    frames, o = [], 0
    while o < len(d):
        assert d[o:o + 4] == b'PRB1', hex(o)
        w, h, origin, index, n = struct.unpack_from('<5I', d, o + 4)
        o += 24
        img = struct.unpack_from('<%dH' % (w * h), d, o)
        o += w * h * 2
        tris = [TRI.unpack_from(d, o + i * TRI.size) for i in range(n)]
        o += n * TRI.size
        frames.append(dict(w=w, h=h, origin=origin, index=index, img=img, tris=tris))
    return frames


def voodoo_wf(oow):
    # renderer shaders.h voodoo_w_depth, before the 1 - wf/65536 mapping.
    if oow >= 1.0:
        return 0
    temp = int(oow * 4294967296.0) & 0xffffffff
    if not temp & 0xffff0000:
        return 0xffff
    e = 31 - (temp.bit_length() - 1)
    return min(((e << 12) | ((~temp >> (19 - e)) & 0xfff)) + 1, 0xffff)


def passes(func, new, old):
    return [False, new < old, new == old, new <= old, new > old, new != old, new >= old, True][func]


def covering(fr, px, py):
    x, y = px + 0.5, py + 0.5
    if fr['origin'] == 1:  # GR_ORIGIN_LOWER_LEFT
        y = fr['h'] - y
    out = []
    for t in fr['tris']:
        seq, batch, path, dmode, dfunc, dmask, afunc, aref, chroma, _, tex, blend = t[:12]
        xs, ys, ws = t[12:15], t[15:18], t[18:21]
        den = (ys[1] - ys[2]) * (xs[0] - xs[2]) + (xs[2] - xs[1]) * (ys[0] - ys[2])
        if abs(den) < 1e-9:
            continue
        l0 = ((ys[1] - ys[2]) * (x - xs[2]) + (xs[2] - xs[1]) * (y - ys[2])) / den
        l1 = ((ys[2] - ys[0]) * (x - xs[2]) + (xs[0] - xs[2]) * (y - ys[2])) / den
        l2 = 1.0 - l0 - l1
        if min(l0, l1, l2) < -1e-6:
            continue
        oow = l0 * ws[0] + l1 * ws[1] + l2 * ws[2]
        out.append(dict(seq=seq, batch=batch, path=path, dmode=dmode, dfunc=dfunc, dmask=dmask, afunc=afunc,
                        aref=aref, chroma=chroma, tex=tex, blend=blend, oow=oow, wf=voodoo_wf(oow),
                        min_oow=min(ws), max_oow=max(ws)))
    return out


def resolve(cov):
    depth, winner = 0xffff, None
    for c in cov:
        test = c['dmode'] != 0
        if test and not passes(c['dfunc'], c['wf'], depth):
            c['pass'] = False
            continue
        c['pass'] = True
        if c['dmask']:  # u9.exe draws world geometry with SRC_ALPHA blending at alpha 255
            winner = c
        if test and c['dmask']:
            depth = c['wf']
    return winner


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else GAME + r'\u9r_probe_0.bin'
    spots_max = int(sys.argv[2]) if len(sys.argv) > 2 else 4
    frames = load(path)
    w, h = frames[0]['w'], frames[0]['h']
    print('%d frames %dx%d, triangles per frame: %s' % (len(frames), w, h, [len(f['tris']) for f in frames]))
    changes = Counter()
    for a, b in zip(frames, frames[1:]):
        for i, (p, q) in enumerate(zip(a['img'], b['img'])):
            if p != q:
                changes[i] += 1
    flick = [i for i, n in changes.items() if n >= 2]
    print('pixels changing in >= 2 frame transitions: %d' % len(flick))
    blocks = Counter((i % w // 16, i // w // 16) for i in flick)
    for (bx, by), n in blocks.most_common(spots_max):
        cand = [i for i in flick if (i % w // 16, i // w // 16) == (bx, by)]
        best = max(cand, key=lambda i: changes[i])
        px, py = best % w, best // w
        print('\n== spot (%d,%d): %d flickering px in its 16x16 block, pixel changes %d' % (px, py, n, changes[best]))
        for f in frames:
            cov = covering(f, px, py)
            win = resolve(cov)
            print(' frame %d colour %04x, %d covering, winner seq %s batch %s' % (
                f['index'], f['img'][best], len(cov), win and win['seq'], win and win['batch']))
            for c in cov:
                print('   seq %6d b%-4d path %d dm %d %-8s mask %d at %s/%d ck %d tex %08x bl %04x oow %.7g wf %04x '
                      'tri oow %.4g..%.4g %s' % (
                          c['seq'], c['batch'], c['path'], c['dmode'], CMP[c['dfunc']], c['dmask'], CMP[c['afunc']],
                          c['aref'], c['chroma'], c['tex'], c['blend'], c['oow'], c['wf'], c['min_oow'], c['max_oow'],
                          'pass' if c['pass'] else 'fail'))


if __name__ == '__main__':
    main()

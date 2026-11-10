"""Summarizes a [Debug] TracePops capture (u9r_pops.csv, see src/glide2x/pop_trace.cpp).

Usage: python tools/pops.py <dir with u9r_pops.csv> [more dirs...]

A row is "visible" when the object's projected circle overlaps the game screen (sx, sy, px in game
pixels; screen size from the "pop trace: camera" log line, center * 2). Camera-cut frames (more
than CUT objects entering at once) are reported apart: everything changes on a cut anyway.
"""
import collections
import csv
import os
import re
import sys

CUT = 100


def screen(d):
    log = os.path.join(d, 'u9remaster.log')
    if os.path.exists(log):
        for line in open(log, errors='replace'):
            m = re.search(r'pop trace: camera \S+ focal \S+ center ([\d.]+)/([\d.]+)', line)
            if m:
                return 2 * float(m.group(1)), 2 * float(m.group(2))
    return 854.0, 480.0


def where(r, w, h):
    if not r['sx']:
        return 'gone'
    sx, sy, px = float(r['sx']), float(r['sy']), float(r['px'])
    if float(r['depth'] or 0) <= 1:
        return 'behind'
    e = min(sx, w - sx, sy, h - sy)
    return 'outside' if e < -px else ('edge' if e < px else 'inside')


def summarize(d):
    w, h = screen(d)
    rows = list(csv.DictReader(open(os.path.join(d, 'u9r_pops.csv'))))
    drawn_enter = lambda r: r['event'] == 'enter' and r['cause'] in ('', 'cell')  # noqa: E731
    enters = collections.Counter(int(r['frame']) for r in rows if drawn_enter(r))
    cuts = {f for f, n in enters.items() if n > CUT}
    frames = max((int(r['frame']) for r in rows), default=0)
    print(f'== {d}: {len(rows)} rows, {frames} frames, screen {w:.0f}x{h:.0f}, cut frames {len(cuts)}')
    for line in open(os.path.join(d, 'u9remaster.log'), errors='replace'):
        if 'loader budget' in line:
            print('  ', line.split('] ', 1)[-1].strip())
    tally = collections.Counter()
    sizes = collections.defaultdict(list)
    for r in rows:
        if not r['obj'] and r['event'] != 'leave':
            continue
        drawn_change = r['event'] in ('show', 'lod', 'model') or drawn_enter(r) or (r['event'] == 'leave' and r['cause'] == '')
        hide = r['event'] == 'hide'
        if not (drawn_change or hide):
            continue
        k = (r['event'], r['cause'] or '-', 'cut' if int(r['frame']) in cuts else 'steady', where(r, w, h))
        tally[k] += 1
        if r['px']:
            sizes[k].append(float(r['px']))
    print(f"   {'event':6} {'cause':7} {'when':6} {'where':8} {'count':>6} {'px p50':>7} {'px p90':>7}")
    for k, n in sorted(tally.items(), key=lambda kv: -kv[1]):
        v = sorted(sizes[k])
        p50 = v[len(v) // 2] if v else 0
        p90 = v[int(len(v) * 0.9)] if v else 0
        print(f'   {k[0]:6} {k[1]:7} {k[2]:6} {k[3]:8} {n:6} {p50:7.1f} {p90:7.1f}')
    cells = [r for r in rows if r['event'] == 'cell']
    if cells:
        shown = [r for r in cells if r['cause'] == 'cell']
        pend = sorted(int(r['lod_from']) for r in cells)
        frames_with = len({r['frame'] for r in cells})
        print(f'   cell loads completed {len(cells)} ({len(shown)} shown) on {frames_with} frames; '
              f'pending queue p50 {pend[len(pend) // 2]} max {pend[-1]}')


def decode_video(path):
    """Game frame number per video frame from the TracePops stamp (layout in overlay.cpp)."""
    import subprocess

    import numpy as np
    probe = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                            'stream=width,height', '-of', 'csv=p=0', path], capture_output=True, text=True)
    w, h = (int(v) for v in probe.stdout.strip().split(','))
    cell = max(4, h // 120)
    cw, ch = 27 * cell, 4 * cell
    proc = subprocess.Popen(['ffmpeg', '-v', 'error', '-i', path, '-vf', f'crop={cw}:{ch}:0:{h - ch},format=gray',
                             '-f', 'rawvideo', '-'], stdout=subprocess.PIPE)
    out = []
    row = int(1.5 * cell)  # Bit row center inside the crop (box top = h - 4 cells, bits at h - 3 cells).
    cols = [int((1.5 + i) * cell) for i in range(26)]
    while True:
        buf = proc.stdout.read(cw * ch)
        if len(buf) < cw * ch:
            break
        img = np.frombuffer(buf, np.uint8).reshape(ch, cw)
        bits = [img[row, c] > 128 for c in cols]
        if not bits[0] or bits[25]:
            out.append(None)  # Guards missing: no stamp (menus, loading) or a torn frame.
            continue
        n = 0
        for b in bits[1:25]:
            n = n * 2 + int(b)
        out.append(n)
    return out


args = sys.argv[1:]
if args and args[0] == '--video':
    stamps = decode_video(args[1])
    ok = [s for s in stamps if s is not None]
    rep = collections.Counter(ok)
    steps = collections.Counter(b - a for a, b in zip(ok, ok[1:]))
    print(f'{len(stamps)} video frames, {len(ok)} stamped, game frames {min(ok) if ok else "-"}..'
          f'{max(ok) if ok else "-"}, repeats {sum(1 for v in rep.values() if v > 1)}, steps {steps.most_common(5)}')
    sys.exit()
for d in args:
    summarize(d)

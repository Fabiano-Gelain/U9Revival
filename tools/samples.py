"""Aggregates TraceFrames stack samples (u9r_samples.csv) by u9.exe function or module:
python tools/samples.py <samples.csv> [top] [min_frame_ms]

Exclusive = the sampled EIP was in the function; inclusive = the function was anywhere on the
EBP-chain stack. Addresses outside u9.exe are attributed to the module from the '#mod' rows.
Rows: frame, frame_ms (time since the frame's update began), zones (active TraceFrames zones
bitmask, see frame_trace.cpp Zone), eip, callers...
"""
import bisect
import csv
import os
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZONES = ['update', 'render', 'tick', 'logic', 'sound', 'swap', 'pace', 'wait', 'objects', 'mesh', 'camlist']


def load_functions():
    rows = csv.DictReader(open(os.path.join(ROOT, 're', 'exports', 'functions.tsv')), delimiter='\t')
    funcs = sorted((int(r['address'], 16), int(r['size'] or 0)) for r in rows)
    return [f[0] for f in funcs], funcs


def zone_name(mask):
    names = [z for i, z in enumerate(ZONES) if mask & (1 << i)]
    return '+'.join(names) if names else 'outside'


def main():
    path = sys.argv[1]
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 25
    min_ms = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
    starts, funcs = load_functions()

    rows, mods = [], {}
    with open(path, newline='') as fh:
        header = next(fh).strip().split(',')
        first = header.index('eip')
        has_zones = 'zones' in header
        for line in fh:
            parts = line.strip().split(',')
            if parts[0] == '#mod':
                mods[int(parts[2], 16)] = (int(parts[3], 16), parts[1])
                continue
            if len(parts) <= first or float(parts[1]) < min_ms:
                continue
            rows.append(parts)
    mod_starts = sorted(mods)

    def name(a):
        if 0x401000 <= a < 0x740000:
            k = bisect.bisect_right(starts, a) - 1
            return f'{funcs[k][0]:08x}' if k >= 0 else f'?{a:08x}'
        k = bisect.bisect_right(mod_starts, a) - 1
        if k >= 0 and a < mod_starts[k] + mods[mod_starts[k]][0]:
            return mods[mod_starts[k]][1]
        return 'external'

    excl, incl, frames, zones = Counter(), Counter(), Counter(), Counter()
    for parts in rows:
        frames[parts[0]] += 1
        if has_zones:
            zones[zone_name(int(parts[2], 16))] += 1
        addrs = [int(x, 16) for x in parts[first:]]
        excl[name(addrs[0])] += 1
        for f in set(name(a) for a in addrs):
            incl[f] += 1
    n = len(rows)
    if not n:
        print('no samples')
        return
    print(f'{n} samples in {len(frames)} frames ({len(mods)} modules listed)')
    if zones:
        print('--- zone at sample time ---')
        for z, c in zones.most_common():
            print(f'{z:24} {c:6}  {100 * c / n:5.1f}%')
    print('--- exclusive (EIP) ---')
    for f, c in excl.most_common(top):
        print(f'{f:24} {c:6}  {100 * c / n:5.1f}%')
    print('--- inclusive (on stack) ---')
    for f, c in incl.most_common(top):
        print(f'{f:24} {c:6}  {100 * c / n:5.1f}%')


if __name__ == '__main__':
    main()

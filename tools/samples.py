"""Aggregates TraceFrames logic samples (u9r_samples.csv) by u9.exe function:
python tools/samples.py <samples.csv> [top]

Exclusive = the sampled EIP was in the function; inclusive = the function was anywhere on the
EBP-chain stack. Addresses outside u9.exe (system DLLs) are reported as 'external'.
"""
import bisect
import csv
import os
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load_functions():
    rows = csv.DictReader(open(os.path.join(ROOT, 're', 'exports', 'functions.tsv')), delimiter='\t')
    funcs = sorted((int(r['address'], 16), int(r['size'] or 0)) for r in rows)
    return [f[0] for f in funcs], funcs


def main():
    path = sys.argv[1]
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 25
    starts, funcs = load_functions()

    def name(a):
        if not 0x401000 <= a < 0x740000:
            return 'external'
        k = bisect.bisect_right(starts, a) - 1
        return f'{funcs[k][0]:08x}' if k >= 0 else f'?{a:08x}'

    excl, incl, frames = Counter(), Counter(), Counter()
    n = 0
    with open(path, newline='') as fh:
        next(fh)
        for line in fh:
            parts = line.strip().split(',')
            if len(parts) < 3:
                continue
            n += 1
            frames[parts[0]] += 1
            addrs = [int(x, 16) for x in parts[2:]]
            excl[name(addrs[0])] += 1
            for f in set(name(a) for a in addrs):
                incl[f] += 1
    print(f'{n} samples in {len(frames)} frames')
    print('--- exclusive (EIP) ---')
    for f, c in excl.most_common(top):
        print(f'{f}  {c:6}  {100 * c / n:5.1f}%')
    print('--- inclusive (on stack) ---')
    for f, c in incl.most_common(top):
        print(f'{f}  {c:6}  {100 * c / n:5.1f}%')


if __name__ == '__main__':
    main()

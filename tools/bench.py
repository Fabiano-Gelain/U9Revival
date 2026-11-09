"""Per-phase summary of benchmark runs (tools/bench.ps1): python tools/bench.py <label> [label...]

Phases come from the u9r_frames.csv "marker" column (src/glide2x/bench.cpp): 1 idle, 2 camera cuts,
3 slow 360-degree turn, 4 settle. One block per run, so labels side by side compare A/B.
"""
import csv
import os
import statistics
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PHASES = {1: 'idle', 2: 'cuts', 3: 'spin', 4: 'settle'}


def pct(v, p):
    s = sorted(v)
    return s[min(len(s) - 1, int(p / 100 * len(s)))] if s else 0.0


def summarize(label):
    path = os.path.join(ROOT, 're', 'bench', label, 'u9r_frames.csv')
    rows = list(csv.DictReader(open(path, newline='')))
    num = lambda r, k: float(r.get(k) or 0)
    print(f'== {label}: {len(rows)} frames')
    print(f'  {"phase":7s} {"frames":>6s} {"p50":>6s} {"p99":>6s} {"max":>7s} {">25":>4s} {">50":>4s} {"logic>40":>8s}'
          f' {"render":>6s} {"swapsM":>7s} {"cells":>5s} {"light":>6s} {"ldefer":>6s}')
    for ph, name in PHASES.items():
        rs = [r for r in rows if r['marker'] == str(ph)]
        if not rs:
            continue
        iv = [num(r, 'interval_ms') for r in rs]
        print(f'  {name:7s} {len(rs):6d} {pct(iv, 50):6.2f} {pct(iv, 99):6.2f} {max(iv):7.1f} '
              f'{sum(v > 25 for v in iv):4d} {sum(v > 50 for v in iv):4d} '
              f'{sum(num(r, "logic_ms") > 40 for r in rs):8d} '
              f'{statistics.median(num(r, "render_ms") - num(r, "swap_ms") for r in rs):6.2f} '
              f'{sum(num(r, "swaps") for r in rs) / 1e6:7.2f} {sum(num(r, "chunk_loads") for r in rs):5.0f} '
              f'{max(num(r, "light_ms") for r in rs):6.1f} {sum(num(r, "light_deferred") for r in rs):6.0f}')


if __name__ == '__main__':
    for label in sys.argv[1:]:
        summarize(label)

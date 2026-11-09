"""Summarizes a TraceFrames CSV (u9r_frames.csv): python tools/frames.py <csv> [spike_ms] [skip_s]

Prints frame-interval percentiles, the game's dt and GetTickCount step distributions, and for every
spike the per-phase breakdown next to the median frame, so the cause (logic, render, waits, IO,
texture uploads) can be read without loading the whole file.
"""
import csv
import statistics
import sys
from collections import Counter


def pct(v, p):
    s = sorted(v)
    return s[min(len(s) - 1, int(p / 100 * len(s)))]


def main():
    path = sys.argv[1]
    spike = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0
    skip_s = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
    rows = [r for r in csv.DictReader(open(path, newline=''))]
    rows = [r for r in rows if float(r['t_ms']) >= skip_s * 1000]
    num = lambda r, k: float(r[k])
    iv = [num(r, 'interval_ms') for r in rows]
    print(f'{len(rows)} frames, {num(rows[-1], "t_ms") / 1000 - skip_s:.1f} s')
    print('interval ms: ' + '  '.join(f'p{p}={pct(iv, p):.2f}' for p in (1, 50, 90, 99, 99.9)) +
          f'  max={max(iv):.2f}  mean={statistics.mean(iv):.2f}')
    for lim in (17.5, 20, 25, 33.4, 50, 100):
        print(f'  >{lim} ms: {sum(v > lim for v in iv)}', end='')
    print()
    print('game_dt   :', sorted(Counter(r['game_dt'] for r in rows).items(), key=lambda kv: -kv[1])[:10])
    print('gtc_delta :', sorted(Counter(r['gtc_delta'] for r in rows).items(), key=lambda kv: -kv[1])[:10])
    print('ticks/frame:', sorted(Counter(r['ticks'] for r in rows).items()))
    cols = ['update_ms', 'render_ms', 'tick_ms', 'logic_ms', 'sound_ms', 'swap_ms', 'pace_ms',
            'wait_ms', 'wait_n', 'faults', 'read_n', 'read_kb', 'read_ms', 'open_n', 'open_ms', 'map_n', 'tris',
            'polys', 'tex_n', 'tex_kb', 'tex_flush_ms', 'tex_create_ms']
    cols += [c for c in ('objects_ms', 'mesh_ms', 'camlist_ms', 'meshes', 'mesh_tris', 'mesh_gtris', 'mesh_gpolys', 'mesh_fast', 'light_n', 'light_ret', 'light_ms', 'light_max_ms', 'light_max_verts', 'light_deferred', 'sap_n', 'sap_ms', 'sap_max_ms', 'sap_max_swaps', 'swaps', 'chunk_loads', 'chunk_ms')
             if c in rows[0]]
    med = {c: statistics.median(num(r, c) for r in rows) for c in cols}
    print('median    : ' + ' '.join(f'{c.replace("_ms", "")}={med[c]:g}' for c in cols))
    print(f'totals    : faults={sum(num(r, "faults") for r in rows):g} read_kb={sum(num(r, "read_kb") for r in rows):g} '
          f'open_n={sum(num(r, "open_n") for r in rows):g} map_n={sum(num(r, "map_n") for r in rows):g} '
          f'wait_ms={sum(num(r, "wait_ms") for r in rows):.1f}')
    marked = [r for r in rows if r['marker'] == '1']
    if marked:
        mi = [num(r, 'interval_ms') for r in marked]
        print(f'marked (F8): {len(marked)} frames, interval p50={pct(mi, 50):.2f} p99={pct(mi, 99):.2f} max={max(mi):.2f}')
    spikes = [r for r in rows if num(r, 'interval_ms') > spike]
    print(f'--- {len(spikes)} spikes > {spike} ms (showing up to 40, columns differing from median) ---')
    for r in spikes[:40]:
        diff = [f'{c.replace("_ms", "")}={num(r, c):g}' for c in cols
                if abs(num(r, c) - med[c]) > max(1.0, 0.5 * med[c])]
        print(f'#{r["frame"]} t={num(r, "t_ms") / 1000:.2f}s iv={num(r, "interval_ms"):.1f} dt={r["game_dt"]} '
              f'mk={r["marker"]} fl={r["flushed"]} | ' + ' '.join(diff))


if __name__ == '__main__':
    main()

"""Main-thread frame budget from TraceFrames stack samples (u9r_samples.csv, TraceSampleAfterMs=0):
python tools/frame_budget.py <samples.csv> [top]

Splits sampled time into blocks (engine logic, culling/projection, mesh loop, swap/present, waits) by
TraceFrames zone and stack context, then by module/function inside each block. Reported as ms per
frame (sample share x mean frame time), to estimate what could move to other threads.
"""
import bisect
import csv
import ctypes
import ctypes.wintypes as wt
import os
import sys
from collections import Counter, defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZONES = ['update', 'render', 'tick', 'logic', 'sound', 'swap', 'pace', 'wait', 'objects', 'mesh', 'camlist']
SWAP_CALLER = 0x59ffa0  # Glide rasterizer vtable +0xa8 (end of frame -> grBufferSwap)
SYSTEM = {'ntdll.dll', 'kernelbase.dll', 'kernel32.dll', 'win32u.dll'}
DRIVER = {'d3d11.dll', 'dxgi.dll', 'nvwgf2um.dll', 'nvldumd.dll', 'd3d10warp.dll'}


class Symbols:
    """glide2x.dll function names from build/bin/Release/glide2x.pdb (must match the deployed DLL)."""

    class _Info(ctypes.Structure):
        _fields_ = [('SizeOfStruct', wt.ULONG), ('TypeIndex', wt.ULONG), ('Reserved', ctypes.c_uint64 * 2),
                    ('Index', wt.ULONG), ('Size', wt.ULONG), ('ModBase', ctypes.c_uint64), ('Flags', wt.ULONG),
                    ('Value', ctypes.c_uint64), ('Address', ctypes.c_uint64), ('Register', wt.ULONG),
                    ('Scope', wt.ULONG), ('Tag', wt.ULONG), ('NameLen', wt.ULONG), ('MaxNameLen', wt.ULONG),
                    ('Name', ctypes.c_char * 512)]

    def __init__(self, base, size):
        self.ok = False
        self.cache = {}
        dll = os.path.join(ROOT, 'build', 'bin', 'Release', 'glide2x.dll')
        if not os.path.exists(dll[:-3] + 'pdb'):
            return
        self.dbg = ctypes.WinDLL('dbghelp')
        self.h = wt.HANDLE(0x7539)
        self.dbg.SymSetOptions(0x2 | 0x4)
        self.dbg.SymInitialize(self.h, None, False)
        self.dbg.SymLoadModuleEx.restype = ctypes.c_uint64
        self.dbg.SymLoadModuleEx.argtypes = [wt.HANDLE, wt.HANDLE, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint64,
                                             wt.DWORD, ctypes.c_void_p, wt.DWORD]
        self.ok = bool(self.dbg.SymLoadModuleEx(self.h, None, dll.encode(), None, base, size, None, 0))

    def name(self, a):
        if not self.ok:
            return 'glide2x.dll'
        if a not in self.cache:
            si = self._Info()
            si.SizeOfStruct = 88
            si.MaxNameLen = 500
            disp = ctypes.c_uint64()
            ok = self.dbg.SymFromAddr(self.h, ctypes.c_uint64(a), ctypes.byref(disp), ctypes.byref(si))
            n = si.Name.decode(errors='replace') if ok else 'glide2x?'
            self.cache[a] = n.replace("`anonymous namespace'::", '').replace('u9r::', '')
        return self.cache[a]


def main():
    path = sys.argv[1]
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 8
    funcs = sorted(int(r['address'], 16) for r in csv.DictReader(
        open(os.path.join(ROOT, 're', 'exports', 'functions.tsv')), delimiter='\t'))
    mods, rows = [], []
    for line in open(path):
        p = line.rstrip('\n').split(',')
        if p[0] == '#mod':
            mods.append((int(p[2], 16), int(p[3], 16), p[1].lower()))
        elif p[0] != 'frame' and len(p) >= 4:
            rows.append((int(p[0]), float(p[1]), int(p[2], 16), [int(x, 16) for x in p[3:] if x]))
    mods = sorted(set(mods))
    g = [(b, sz) for b, sz, n in mods if n == 'glide2x.dll']
    syms = Symbols(*g[0]) if g else None

    def module(a):
        if 0x400000 <= a < 0x740000:
            return 'u9'
        for b, s, n in mods:
            if b <= a < b + s:
                return n
        return 'external'

    def func(a):
        i = bisect.bisect_right(funcs, a) - 1
        return '%08x' % funcs[i] if i >= 0 else '?'

    frames = len({r[0] for r in rows})
    # Mean frame time from the frames CSV next to the samples file, if present.
    frame_ms = 16.69
    fcsv = os.path.join(os.path.dirname(path), 'u9r_frames.csv')
    if os.path.exists(fcsv):
        iv = [float(r['interval_ms']) for r in csv.DictReader(open(fcsv))]
        if iv:
            frame_ms = sum(iv) / len(iv)
    scale = frame_ms / len(rows)
    blocks = defaultdict(Counter)
    for _, _, zones, stack in rows:
        eip = stack[0]
        m = module(eip)
        z = {ZONES[i] for i in range(len(ZONES)) if zones & (1 << i)}
        if SWAP_CALLER in stack[1:] or any(func(a) == '%08x' % SWAP_CALLER for a in stack[1:] if module(a) == 'u9'):
            block = 'swap/present'
        elif 'mesh' in z:
            block = 'mesh loop (0x5624e0)'
        elif 'objects' in z:
            block = 'DrawObjects other'
        elif 'render' in z:
            block = 'render other'
        elif 'logic' in z:
            block = 'logic'
        elif 'update' in z:
            block = 'update other'
        else:
            block = 'outside frame'
        ours = next((a for a in stack if module(a) == 'glide2x.dll'), None)
        via = ' <- ' + syms.name(ours) if (syms and ours and m != 'glide2x.dll') else ''
        if m in SYSTEM:
            leaf = 'system/wait' + via
        elif m in DRIVER:
            leaf = 'driver' + via
        elif m == 'u9':
            leaf = 'u9 ' + func(eip)
        elif m == 'glide2x.dll' and syms:
            leaf = 'ours ' + syms.name(eip)
        else:
            leaf = m + via
        blocks[block][leaf] += 1
    print(f'{len(rows)} samples, {frames} frames, mean frame {frame_ms:.2f} ms; values = ms per frame')
    order = sorted(blocks, key=lambda b: -sum(blocks[b].values()))
    for b in order:
        c = blocks[b]
        tot = sum(c.values())
        print(f'\n{b:28s} {tot * scale:6.2f} ms')
        for leaf, n in c.most_common(top):
            print(f'    {leaf[:70]:70s} {n * scale:6.2f}')


if __name__ == '__main__':
    main()

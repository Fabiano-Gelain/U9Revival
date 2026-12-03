"""Summarizes the last game session from u9revival.log so a test is judged before anything else.

python tools/logcheck.py [path to u9revival.log]

Reports: hooks/patches that did not install, crashes (unhandled exceptions, minidumps, device loss),
access violations symbolized with the build's PDB (the TraceFrames sampler's handled faults are
marked harmless), crash guard hits, ActorCheck problems and memory peaks. Exit code 1 when
something needs attention.
"""
import ctypes
import ctypes.wintypes as W
import os
import re
import sys

GAME = r'C:\Program Files (x86)\Steam\steamapps\common\Ultima IX'
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build', 'bin', 'Release')
HARMLESS = ('walk_stack', 'contact_read')  # faults inside __try: frame_trace sampler, gpu_water reads of stale actor pointers (actor skipped)


class Symbols:
    def __init__(self):
        self.ok = False
        dll = os.path.join(BUILD, 'glide2x.dll')
        deployed = os.path.join(GAME, 'glide2x.dll')
        if not os.path.exists(dll):
            return
        self.stale = not os.path.exists(deployed) or os.path.getsize(deployed) != os.path.getsize(dll)
        self.dbg = ctypes.WinDLL('dbghelp')
        self.h = W.HANDLE(0x5a5a)
        self.dbg.SymSetOptions(0x2 | 0x10)
        self.dbg.SymInitializeW(self.h, ctypes.c_wchar_p(BUILD), False)
        self.dbg.SymLoadModuleExW.restype = ctypes.c_uint64
        self.base = 0x10000000
        self.ok = bool(self.dbg.SymLoadModuleExW(self.h, None, ctypes.c_wchar_p(dll), None,
                                                 ctypes.c_uint64(self.base), 0x200000, None, 0))

    def name(self, offset):
        if not self.ok:
            return '?'

        class SI(ctypes.Structure):
            _fields_ = [('SizeOfStruct', W.ULONG), ('TypeIndex', W.ULONG), ('Reserved', ctypes.c_uint64 * 2),
                        ('Index', W.ULONG), ('Size', W.ULONG), ('ModBase', ctypes.c_uint64), ('Flags', W.ULONG),
                        ('Value', ctypes.c_uint64), ('Address', ctypes.c_uint64), ('Register', W.ULONG),
                        ('Scope', W.ULONG), ('Tag', W.ULONG), ('NameLen', W.ULONG), ('MaxNameLen', W.ULONG),
                        ('Name', ctypes.c_char * 256)]
        si = SI()
        si.SizeOfStruct = 88
        si.MaxNameLen = 255
        disp = ctypes.c_uint64()
        if not self.dbg.SymFromAddr(self.h, ctypes.c_uint64(self.base + offset), ctypes.byref(disp), ctypes.byref(si)):
            return '?'
        return '%s+0x%x' % (si.Name.decode(errors='replace'), disp.value)


def pe_stamp(path):
    d = open(path, 'rb').read(4096)
    pe = int.from_bytes(d[0x3c:0x40], 'little')
    return int.from_bytes(d[pe + 8:pe + 12], 'little')


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(GAME, 'u9revival.log')
    lines = open(path, encoding='utf-8', errors='replace').read().splitlines()
    stamp = re.compile(r'^\[\s*(\d+)\]')
    times = [int(m.group(1)) for m in map(stamp.match, lines) if m]
    problems = []
    print('session: %d lines, %.1f min' % (len(lines), (times[-1] - times[0]) / 60000 if times else 0))

    skipped = [l for l in lines if re.search(r'\] (hook|patch|strafe|draw distance|camera|input)[^\n]*(skipped|failed)', l)]
    if skipped:
        problems.append('%d hooks/patches not installed' % len(skipped))
        for l in skipped[:10]:
            print('  NOT INSTALLED:', l.split('] ', 1)[-1])

    for key, label in (('unhandled exception', 'CRASH'), ('device lost', 'DEVICE LOST'),
                       ('minidump written', 'DUMP')):
        for l in lines:
            if key in l:
                print('  %s: %s' % (label, l.split('] ', 1)[-1][:200]))
                if label != 'DUMP':
                    problems.append(label.lower())

    syms = Symbols()
    # The DLL logs its PE timestamp at load; symbols only apply when it matches the build's PDB.
    built = pe_stamp(os.path.join(BUILD, 'glide2x.dll'))
    logged = next((int(m.group(1), 16) for m in (re.search(r'build ([0-9a-f]{8})', l) for l in lines[:5]) if m), None)
    if logged != built:
        syms.ok = False
        print('  note: this log is from another build (%s vs %s): glide2x.dll faults are not symbolized'
              % ('%08x' % logged if logged is not None else 'unknown', '%08x' % built))
    av = re.compile(r'access violation at (\S+?)\+([0-9a-f]+) .*?(read|write) ([0-9a-f]+)')
    for l in lines:
        m = av.search(l)
        if not m:
            continue
        module, off = m.group(1), int(m.group(2), 16)
        where = syms.name(off) if module.lower() == 'glide2x.dll' else '0x%x' % (0x400000 + off if module.lower() in ('u9.exe', 'u9_laa.exe') else off)
        harmless = any(h in where for h in HARMLESS)
        if module.lower() == 'glide2x.dll' and where == '?':
            harmless = None  # unknown without symbols
        print('  access violation: %s+%x = %s (%s %s)%s' % (module, off, where, m.group(3), m.group(4),
                                                          ' [harmless, guarded]' if harmless else ''))
        if harmless is False or (harmless is None and module.lower() != 'glide2x.dll'):
            problems.append('access violation in %s' % where)
        elif harmless is None:
            problems.append('unsymbolized glide2x.dll access violation (check by hand)')

    for l in lines:
        m = re.search(r'guard (.+?): (\d+) hits', l)
        if m and int(m.group(2)) > 0:
            print('  GUARD:', l.split('] ', 1)[-1][:200])
            problems.append('guard hits')
    skipped = [l for l in lines if 'collision: narrow phase skipped' in l]
    if skipped:
        print('  COLLISION GUARD: %d mesh(es) without geometry (crash at 0x56c194 avoided), first:' % len(skipped))
        print('    ' + skipped[0].split('] ', 1)[-1][:240])
        problems.append('collision guard hits')
    actor = [l for l in lines if re.search(r'actor check: .*; (no world object|missing cell record|cell not loaded) \d+:', l)]
    if actor:
        print('  ACTOR CHECK:', actor[-1].split('] ', 1)[-1][:200])
        problems.append('actor check problems')

    # Cost table of our D3D resources (MemoryMap): the last one, creators symbolized when possible.
    starts = [i for i, l in enumerate(lines) if '] d3d resources:' in l]
    if starts:
        i = starts[-1]
        print('  ' + lines[i].split('] ', 1)[-1].split(' by creator')[0])
        for l in lines[i + 1:i + 21]:
            m = re.search(r'^\[\s*\d+\]\s+(.*?)\s+(\S+)\+([0-9a-f]+)$', l)
            if not m:
                break
            where = syms.name(int(m.group(3), 16)) if m.group(2).lower() == 'glide2x.dll' else m.group(2) + '+' + m.group(3)
            print('    %s  %s' % (m.group(1), where))

    mem = [l for l in lines if re.search(r'\] memory( \(window close\))?: ', l)]
    if mem:
        last = mem[-1]
        peak = re.search(r'peak (\d+); largest free block (\d+) MB \(lowest (\d+)\)', last)
        priv = re.search(r'private (\d+) MB \(peak (\d+)\)', last)
        vid = re.search(r'video local (\d+)', last)
        if peak:
            print('  memory: address space peak %s MB, lowest largest-free block %s MB, private peak %s MB, video %s MB'
                  % (peak.group(1), peak.group(3), priv.group(2) if priv else '?', vid.group(1) if vid else '?'))
            if int(peak.group(3)) < 64:
                problems.append('largest free block below 64 MB')

    print('result: ' + ('ATTENTION: ' + '; '.join(sorted(set(problems))) if problems else 'clean'))
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())

"""Reads u9.exe memory from a minidump (u9remaster_*.dmp) by virtual address.

python tools/dmp.py <dump> [expr ...]      expr: 0x131f668 (dword), [0x131f668]+0xe8 (deref chain)
python tools/dmp.py <dump> --avatar         Avatar / controller / input-mode state (soft-lock triage)
As a module: Dump(path).u32(va), .read(va, n), .f32(va).
"""
import mmap
import re
import struct
import sys

MOVE_DIR = ['IDLE', 'FORWARD', 'BACKWARD', 'LEFT', 'RIGHT', 'TURNLEFT', 'TURNRIGHT', 'DIVE', 'MOVETO', 'STEEP',
            'CLIMB', 'JUMP', 'FIXUP']
MOVE_MODE = ['WALK', 'RUN', 'TREADWATER', 'SWIM', 'FLY', 'JUMP', 'SLIDE', 'FALL', 'LADDER']


class Dump:
    def __init__(self, path):
        self.f = open(path, 'rb')
        self.m = mmap.mmap(self.f.fileno(), 0, access=mmap.ACCESS_READ)
        sig, _, n, rva = struct.unpack_from('<4sIII', self.m, 0)
        assert sig == b'MDMP', 'not a minidump'
        self.ranges = []  # (va, size, file offset)
        for i in range(n):
            t, size, r = struct.unpack_from('<III', self.m, rva + i * 12)
            if t == 9:  # Memory64ListStream (full-memory dumps)
                cnt, base = struct.unpack_from('<QQ', self.m, r)
                off = base
                for j in range(cnt):
                    va, sz = struct.unpack_from('<QQ', self.m, r + 16 + j * 16)
                    self.ranges.append((va, sz, off))
                    off += sz
            elif t == 5:  # MemoryListStream (small dumps)
                cnt = struct.unpack_from('<I', self.m, r)[0]
                for j in range(cnt):
                    va, sz, loc = struct.unpack_from('<QII', self.m, r + 4 + j * 16)
                    self.ranges.append((va, sz, loc))
        self.ranges.sort()

    def read(self, va, n):
        for base, sz, off in self.ranges:
            if base <= va and va + n <= base + sz:
                return self.m[off + va - base:off + va - base + n]
        return None

    def u32(self, va):
        b = self.read(va, 4)
        return None if b is None else struct.unpack('<I', b)[0]

    def i32(self, va):
        b = self.read(va, 4)
        return None if b is None else struct.unpack('<i', b)[0]

    def u8(self, va):
        b = self.read(va, 1)
        return None if b is None else b[0]

    def f32(self, va):
        b = self.read(va, 4)
        return None if b is None else struct.unpack('<f', b)[0]


def label(table, v):
    return table[v] if v is not None and 0 <= v < len(table) else str(v)


def avatar(d):
    h = lambda v: 'unreadable' if v is None else hex(v)
    cam = d.u32(0x850228)
    inp = d.u32(cam + 0xc8) if cam else None
    print('input object [[0x850228]+0xc8]', h(inp), 'mode (+8, 1 = free cursor)', d.i32(inp + 8) if inp else None)
    ctl = d.u32(0x131f668)
    print('controller [0x131f668]', h(ctl))
    if not ctl:
        return
    print('  +0x14 lateral', d.i32(ctl + 0x14), '+0x18 forward', d.i32(ctl + 0x18), '+0x1c block', d.u8(ctl + 0x1c),
          '+0x1d key active', d.u8(ctl + 0x1d), '+0x1e moving', d.u8(ctl + 0x1e), '+0x20 free camera',
          d.u8(ctl + 0x20), '+0x50 block', d.u8(ctl + 0x50))
    obj = d.u32(ctl)
    act = d.u32(obj + 0xe8) if obj else None
    print('Avatar object', h(obj), 'actor [obj+0xe8]', h(act))
    if obj:
        print('  position +0x1bc', [round(d.f32(obj + 0x1bc + 4 * i) or 0, 2) for i in range(3)],
              'portal space +0x1c', d.i32(obj + 0x1c))
    if act:
        print('  mode +0x144', label(MOVE_MODE, d.i32(act + 0x144)), ' direction +0x148',
              label(MOVE_DIR, d.i32(act + 0x148)), ' queued commands +0x5e8', d.i32(act + 0x5e8))


def expr(d, s):
    # "[0x131f668]+0xe8" style: brackets dereference, + adds.
    tok = re.findall(r'\[|\]|\+?0x[0-9a-fA-F]+|\+?\d+', s)
    stack = [0]
    for t in tok:
        if t == '[':
            stack.append(0)
        elif t == ']':
            v = d.u32(stack.pop())
            stack[-1] += v if v is not None else 0
        else:
            stack[-1] += int(t.lstrip('+'), 0)
    va = stack[0]
    return va, d.u32(va)


def main():
    d = Dump(sys.argv[1])
    if '--avatar' in sys.argv:
        avatar(d)
        return
    for s in sys.argv[2:]:
        va, v = expr(d, s)
        print(f'{s} -> {va:#x}: {v:#x}' if v is not None else f'{s} -> {va:#x}: unreadable')


if __name__ == '__main__':
    main()

"""Disassembles u9.exe at a virtual address: python tools/disasm.py 0x433690 [count]"""
import struct
import sys

import capstone

EXE = r'C:\Program Files (x86)\Steam\steamapps\common\Ultima IX\u9.exe'


def load():
    d = open(EXE, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    n = struct.unpack_from('<H', d, pe + 6)[0]
    opt = struct.unpack_from('<H', d, pe + 20)[0]
    secs = []
    for i in range(n):
        o = pe + 24 + opt + 40 * i
        vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
        secs.append((0x400000 + va, vs, ro, rs))
    return d, secs


def va2off(secs, va):
    for base, vs, ro, rs in secs:
        if base <= va < base + rs:
            return ro + va - base
    raise ValueError(hex(va))


def main():
    if sys.argv[1] == "--calls":
        for t in sys.argv[2:]:
            print(t, [hex(a) for a in find_calls(int(t, 16))])
        return
    va = int(sys.argv[1], 16)
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 40
    d, secs = load()
    off = va2off(secs, va)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    for i, ins in enumerate(md.disasm(d[off:off + count * 15], va)):
        if i >= count:
            break
        print(f'{ins.address:08x}  {ins.mnemonic} {ins.op_str}')


def find_calls(target):
    """Returns addresses of E8/E9 rel32 instructions whose destination is target (finds callers Ghidra missed)."""
    d, secs = load()
    base, vs, ro, rs = secs[0]
    out = []
    for off in range(ro, ro + rs - 5):
        if d[off] in (0xE8, 0xE9):
            va = base + off - ro
            if va + 5 + struct.unpack_from('<i', d, off + 1)[0] == target:
                out.append(va)
    return out


if __name__ == '__main__':
    main()

"""Prints aligned disassembly context around u9.exe addresses: python tools/ctx.py before after addr..."""
import sys

import os

import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import disasm


def context(d, secs, md, va, before, after):
    off = disasm.va2off(secs, va)
    for back in range(before * 6, 0, -1):
        ins = list(md.disasm(d[off - back:off + after * 15], va - back))
        addrs = [i.address for i in ins]
        if va in addrs:
            k = addrs.index(va)
            return ins[max(0, k - before):k + after + 1]
    return list(md.disasm(d[off:off + after * 15], va))[:after + 1]


def main():
    before, after = int(sys.argv[1]), int(sys.argv[2])
    d, secs = disasm.load()
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    for a in sys.argv[3:]:
        va = int(a, 16)
        print(f'== {va:08x}')
        for i in context(d, secs, md, va, before, after):
            print(f'{">" if i.address == va else " "}{i.address:08x}  {i.mnemonic} {i.op_str}')


if __name__ == '__main__':
    main()

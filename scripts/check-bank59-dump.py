#!/usr/bin/env python3
"""A2-849: is the Bank-59 engine's code still what was loaded?

Compares an A2_BANKDUMPS dump of bank $3B against bank59_vfs.bin over the
ELF's code and read-only sections (data/bss/stacks change legitimately).

usage: check-bank59-dump.py DUMP ELF IMAGE [--base 0200] [--objdump PATH]
Exit 0 intact, 1 modified, 2 cannot tell.
"""
import argparse
import glob
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOAD = 0x0200


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('dump')
    ap.add_argument('elf')
    ap.add_argument('image')
    ap.add_argument('--base', default='0200')
    ap.add_argument('--objdump')
    a = ap.parse_args()
    tool = a.objdump or next(iter(sorted(glob.glob(os.path.join(
        ROOT, 'toolchains/.install/llvm-mos*/bin/llvm-objdump')))), None)
    if not tool:
        print('check-bank59-dump: no llvm-objdump')
        return 2
    base = int(a.base, 16)
    dump = open(a.dump, 'rb').read()
    image = open(a.image, 'rb').read()
    out = subprocess.run([tool, '-h', a.elf], capture_output=True, text=True,
                         check=True).stdout
    checked, bad = 0, []
    for line in out.splitlines():
        w = line.split()
        if len(w) < 4 or not w[1].startswith(('.text', '.rodata',
                                              '.bank59_entry')):
            continue
        size, vma = int(w[2], 16), int(w[3], 16)
        for addr in range(vma, vma + size):
            i, j = addr - base, addr - LOAD
            if not (0 <= i < len(dump) and 0 <= j < len(image)):
                print('check-bank59-dump: $%04X outside dump or image' % addr)
                return 2
            checked += 1
            if dump[i] != image[j]:
                bad.append((addr, image[j], dump[i]))
    if not checked:
        print('check-bank59-dump: no code sections found')
        return 2
    for addr, want, got in bad[:16]:
        print('  $%04X: loaded $%02X now $%02X' % (addr, want, got))
    if bad:
        print('check-bank59-dump: MODIFIED, %d of %d bytes differ ($%04X-$%04X)'
              % (len(bad), checked, bad[0][0], bad[-1][0]))
        return 1
    print('check-bank59-dump: intact (%d code/rodata bytes)' % checked)
    return 0


if __name__ == '__main__':
    sys.exit(main())

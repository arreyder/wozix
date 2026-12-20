#!/usr/bin/env python3
"""Extract a flat binary from a 32-bit LE ELF's allocatable PROGBITS
sections (the slim.ld nostartfiles links carry no PT_LOAD headers).
Usage: elf2flat.py <elf> <out.bin>"""
import struct
import sys


def main():
    prefix = sys.argv[3] if len(sys.argv) > 3 else None
    if prefix == '-':
        prefix = None
    min_addr = int(sys.argv[4], 0) if len(sys.argv) > 4 else 0x200
    data = open(sys.argv[1], 'rb').read()
    if data[:4] != b'\x7fELF' or data[4] != 1 or data[5] != 1:
        sys.exit('not a 32-bit LE ELF')
    e_shoff, = struct.unpack_from('<I', data, 0x20)
    e_shentsize, e_shnum = struct.unpack_from('<HH', data, 0x2E)
    e_shstrndx, = struct.unpack_from('<H', data, 0x32)
    str_off = e_shoff + e_shstrndx * e_shentsize
    _n, _t, _f, _a, strtab_off, _s = struct.unpack_from('<IIIIII', data, str_off)
    def sec_name(o):
        end = data.index(b'\0', strtab_off + o)
        return data[strtab_off + o:end].decode()
    secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        name_off, sh_type, _flags, sh_addr, sh_offset, sh_size = \
            struct.unpack_from('<IIIIII', data, off)
        if sh_type != 1 or not sh_size or sh_addr < min_addr:  # SHT_PROGBITS in RAM
            continue
        nm = sec_name(name_off)
        if prefix:
            if not nm.startswith(prefix):
                continue
        elif nm.startswith('.wzcopy'):
            continue  # slot-space copy extracted separately with a prefix
        secs.append((sh_addr, sh_offset, sh_size))
    if not secs:
        sys.exit('no allocatable PROGBITS sections')
    base = min(s[0] for s in secs)
    end = max(s[0] + s[2] for s in secs)
    img = bytearray(end - base)
    for addr, off, size in secs:
        img[addr - base:addr - base + size] = data[off:off + size]
    open(sys.argv[2], 'wb').write(img)
    print(f'flat {len(img)} B from ${base:04X}')


if __name__ == '__main__':
    main()

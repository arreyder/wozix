#!/usr/bin/env python3
"""Extract a flat //e load image from a 32-bit LLVM-MOS ELF (A2-1868).

Usage: extract_flat_elf.py ELF --vaddr 0x3000 --out FILE

Writes the PT_LOAD bytes starting at --vaddr (the image base the harness
and a2emu65 load) and prints the sdk_halt symbol address, if present, so
the Makefile/shell can record where the guest parks.
"""
import argparse
import struct
import sys


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("--vaddr", type=lambda v: int(v, 0), default=0x3000)
    ap.add_argument("--out", required=True)
    ap.add_argument("--halt-symbol", default="sdk_halt")
    args = ap.parse_args()

    with open(args.elf, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF" or data[4] != 1:
        print("extract_flat_elf: not a 32-bit ELF", file=sys.stderr)
        return 1

    phoff = struct.unpack_from("<I", data, 0x1C)[0]
    phentsize = struct.unpack_from("<H", data, 0x2A)[0]
    phnum = struct.unpack_from("<H", data, 0x2C)[0]

    flat = None
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _f, _a = \
            struct.unpack_from("<IIIIIIII", data, off)
        if p_type != 1:  # PT_LOAD
            continue
        if p_vaddr <= args.vaddr < p_vaddr + p_filesz:
            start = p_offset + (args.vaddr - p_vaddr)
            flat = data[start:start + (p_filesz - (args.vaddr - p_vaddr))]
            break
    if flat is None:
        print("extract_flat_elf: no PT_LOAD containing %#x" % args.vaddr,
              file=sys.stderr)
        return 1
    with open(args.out, "wb") as f:
        f.write(flat)

    # symbol table (SHT_SYMTAB)
    shoff = struct.unpack_from("<I", data, 0x20)[0]
    shentsize = struct.unpack_from("<H", data, 0x2E)[0]
    shnum = struct.unpack_from("<H", data, 0x30)[0]
    shstrndx = struct.unpack_from("<H", data, 0x32)[0]
    halt = None
    if shoff and shnum:
        shstr = struct.unpack_from("<IIIIIIIIII", data,
                                   shoff + shstrndx * shentsize)
        strtab_off = shstr[4]
        for i in range(shnum):
            sh = struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize)
            if sh[1] != 2:  # SHT_SYMTAB
                continue
            sym_off, sym_size, sym_link, sym_entsize = sh[4], sh[5], sh[6], sh[9]
            str_off = struct.unpack_from("<IIIIIIIIII", data,
                                         shoff + sym_link * shentsize)[4]
            count = sym_size // sym_entsize if sym_entsize else 0
            for s in range(count):
                so = sym_off + s * sym_entsize
                st_name, st_value = struct.unpack_from("<II", data, so)
                end = data.find(b"\x00", str_off + st_name)
                name = data[str_off + st_name:end].decode()
                if name == args.halt_symbol:
                    halt = st_value
            break
        _ = strtab_off
    print("halt=%s flat=%d" % (hex(halt) if halt is not None else "?",
                               len(flat)))
    return 0 if halt is not None else 0


if __name__ == "__main__":
    sys.exit(main())

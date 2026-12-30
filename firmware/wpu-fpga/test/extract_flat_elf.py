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

    # Merge EVERY PT_LOAD at or above --vaddr: the linker can place the
    # halt/init sections in separate segments, and dropping them left the
    # guest parking in unloaded RAM (A2-1889).
    segs = []
    hi = args.vaddr
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _f, _a = \
            struct.unpack_from("<IIIIIIII", data, off)
        if p_type != 1 or p_filesz == 0:  # only real PT_LOAD content
            continue
        if p_vaddr + p_filesz <= args.vaddr:
            continue
        segs.append((p_vaddr, p_offset, p_filesz))
        hi = max(hi, p_vaddr + p_filesz)
    if not segs:
        print("extract_flat_elf: no PT_LOAD at or above %#x" % args.vaddr,
              file=sys.stderr)
        return 1
    flat = bytearray(hi - args.vaddr)
    for p_vaddr, p_offset, p_filesz in segs:
        src = p_offset + max(0, args.vaddr - p_vaddr)
        dst = max(0, p_vaddr - args.vaddr)
        n = p_filesz - max(0, args.vaddr - p_vaddr)
        flat[dst:dst + n] = data[src:src + n]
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

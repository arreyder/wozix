#!/usr/bin/env python3
"""check_gh19_layout.py -- A2-1897 bare-image size/stack layout gate.

The GH19 guest images are loaded flat below the armed window and run on
a soft stack that the image itself must initialize (A2-1893).  This gate
checks, from the linked ELF + extracted flat image, the invariants whose
violation has already cost two tasks:

  1. the flat image ends where the ELF's last PT_LOAD ends (extractor
     and ELF agree),
  2. the image never covers the card-presence gate byte ($3FFE),
  3. the soft stack is at least --margin bytes above the image,
  4. the soft stack stays below the armed window base,
  5. the armed window stays in data RAM (below the $C0xx I/O).

usage: check_gh19_layout.py ELF BIN --load 0x1000 [--window-base 0x4000]
       [--window-len 0x4000] [--gate 0x3FFE] [--margin 0x100]
exit: 0 pass, 1 violation, 2 bad input.
"""
import argparse
import struct
import sys


def parse_elf(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF" or data[4] != 1:
        raise ValueError("not a 32-bit ELF")
    phoff = struct.unpack_from("<I", data, 0x1C)[0]
    phentsize = struct.unpack_from("<H", data, 0x2A)[0]
    phnum = struct.unpack_from("<H", data, 0x2C)[0]
    segs = []
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, _p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _f, _a = \
            struct.unpack_from("<IIIIIIII", data, off)
        if p_type == 1 and p_filesz:
            segs.append((p_vaddr, p_filesz))
    shoff = struct.unpack_from("<I", data, 0x20)[0]
    shentsize = struct.unpack_from("<H", data, 0x2E)[0]
    shnum = struct.unpack_from("<H", data, 0x30)[0]
    shstrndx = struct.unpack_from("<H", data, 0x32)[0]
    stack = None
    if shoff and shnum:
        shstr = struct.unpack_from("<IIIIIIIIII", data,
                                   shoff + shstrndx * shentsize)
        strtab = shstr[4]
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
                if name == "__stack":
                    stack = st_value
            break
        _ = strtab
    return segs, stack


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("bin")
    ap.add_argument("--load", type=lambda v: int(v, 0), default=0x1000)
    ap.add_argument("--window-base", type=lambda v: int(v, 0), default=0x4000)
    ap.add_argument("--window-len", type=lambda v: int(v, 0), default=0x4000)
    ap.add_argument("--gate", type=lambda v: int(v, 0), default=0x3FFE)
    ap.add_argument("--margin", type=lambda v: int(v, 0), default=0x100)
    args = ap.parse_args()

    try:
        segs, stack = parse_elf(args.elf)
        with open(args.bin, "rb") as f:
            flat = f.read()
    except (OSError, ValueError, struct.error) as exc:
        print("layout: ERROR %s" % exc, file=sys.stderr)
        return 2

    if stack is None:
        print("layout: ERROR no __stack symbol in %s" % args.elf,
              file=sys.stderr)
        return 2
    hi = max((v + n for v, n in segs if v + n > args.load), default=None)
    if hi is None:
        print("layout: ERROR no PT_LOAD at/above %#x" % args.load,
              file=sys.stderr)
        return 2
    image_end = args.load + len(flat)
    window_end = args.window_base + args.window_len

    checks = [
        ("elf-vs-flat", hi == image_end,
         "elf end %#x == flat end %#x" % (hi, image_end)),
        ("image-below-gate", image_end <= args.gate,
         "image end %#x <= gate %#x" % (image_end, args.gate)),
        ("stack-above-image", stack >= image_end + args.margin,
         "stack %#x >= image end %#x + margin %#x"
         % (stack, image_end, args.margin)),
        ("stack-below-window", stack <= args.window_base,
         "stack %#x <= window base %#x" % (stack, args.window_base)),
        ("window-in-ram", window_end <= 0xC000,
         "window end %#x <= $C000" % window_end),
    ]
    bad = [c for c in checks if not c[1]]
    print("layout: %s (%d checks, %d failures) image=%#x..%#x stack=%#x "
          "window=%#x..%#x flat=%d" %
          ("PASS" if not bad else "FAIL", len(checks), len(bad),
           args.load, image_end, stack, args.window_base, window_end,
           len(flat)))
    for name, ok, detail in checks:
        print("  %-18s %s  %s" % (name, "ok" if ok else "FAIL", detail))
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())

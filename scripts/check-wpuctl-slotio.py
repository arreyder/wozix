#!/usr/bin/env python3
"""A2-1571: prove single-bus-cycle $C0n0 slot I/O in the built wpuctl.

RAM-window reads of a device register pop/waste bus cycles on a real
slot card (a page-crossing indexed absolute read performs a dummy
read at the un-crossed address first; an RMW performs read+write).
wpuctl's guest transport (apps/maux/wpuctl.c guest_put/guest_get)
must therefore touch the $C0n0 window only through zero-page
indirect (lda ($zp) / sta ($zp)) -- exactly one bus access per deref,
no index, no page cross.

This checker disassembles the wpuctl ELF with llvm-objdump and fails
when:
  * guest_put/guest_get are missing (they are __attribute__((noinline))),
  * either body lacks a zp-indirect lda (guest_put also needs a
    zp-indirect sta; guest_get needs >= 2 zp-indirect lda sites:
    RXCNT poll + RX pop),
  * either body uses absolute indexed addressing ($xxxx,x / $xxxx,y),
  * either body uses an RMW mnemonic on an absolute operand,
  * any instruction anywhere in the binary has an absolute operand in
    the $C000-$CFFF I/O window (RAM lives below $BF00 in this image).

Usage: check-wpuctl-slotio.py [--self-test] [ELF]
Default ELF: build/bin/maux-llvm/wpuctl.bin.elf under the repo root.
"""
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FUNC_RE = re.compile(r"^[0-9a-f]+ <([^>]+)>:\s*$")
INSN_RE = re.compile(
    r"^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2} )+\s*(\S+)\s*(.*?)\s*(?:;.*)?$"
)
ABS_INDEXED_RE = re.compile(r"^\$[0-9a-f]{4},[xy]$")
ABS_RE = re.compile(r"^\$([0-9a-f]{4})$")
RMW = {"inc", "dec", "asl", "lsr", "rol", "ror"}


def parse_functions(text):
    funcs = {}
    cur = None
    for line in text.splitlines():
        m = FUNC_RE.match(line)
        if m:
            cur = m.group(1)
            funcs.setdefault(cur, [])
            continue
        if cur is None:
            continue
        im = INSN_RE.match(line)
        if im:
            funcs[cur].append((im.group(1), im.group(2).strip()))
    return funcs


def check_disasm(text):
    """Return list of failure strings for a disassembly text."""
    fails = []
    funcs = parse_functions(text)

    def body(name):
        if name not in funcs:
            fails.append(f"missing function {name}")
            return []
        return funcs[name]

    def is_zp_ind(op):
        return op.startswith("($")

    for name in ("guest_put", "guest_get"):
        insns = body(name)
        for mn, op in insns:
            if ABS_INDEXED_RE.match(op):
                fails.append(f"{name}: absolute indexed '{mn} {op}' "
                             "(page-cross dummy read risk)")
            if mn in RMW and ABS_RE.match(op):
                fails.append(f"{name}: RMW on absolute '{mn} {op}'")
    put = funcs.get("guest_put", [])
    get = funcs.get("guest_get", [])
    if put:
        if not any(mn == "lda" and is_zp_ind(op) for mn, op in put):
            fails.append("guest_put: no zp-indirect lda (TXFREE poll)")
        if not any(mn == "sta" and is_zp_ind(op) for mn, op in put):
            fails.append("guest_put: no zp-indirect sta (TX push)")
    if get:
        n_lda = sum(1 for mn, op in get if mn == "lda" and is_zp_ind(op))
        if n_lda < 2:
            fails.append(f"guest_get: {n_lda} zp-indirect lda site(s), "
                         "need >= 2 (RXCNT poll + RX pop)")
    for fname, insns in funcs.items():
        for mn, op in insns:
            m = ABS_RE.match(op)
            if m and 0xC000 <= int(m.group(1), 16) <= 0xCFFF:
                fails.append(f"{fname}: absolute I/O-window access "
                             f"'{mn} {op}' (use zp-indirect)")
    return fails


def self_test():
    good = (
        "00001000 <guest_put>:\n"
        "    1000:\t b2 02 \tlda\t($2)\n"
        "    1002:\t 92 02 \tsta\t($2)\n"
        "    1004:\t 60 \t rts\n"
        "00001010 <guest_get>:\n"
        "    1010:\t b2 02 \tlda\t($2)\n"
        "    1012:\t b2 02 \tlda\t($2)\n"
        "    1014:\t 60 \t rts\n"
    )
    bad = good.replace("lda\t($2)", "lda\t$c080,x", 1)
    assert check_disasm(good) == [], check_disasm(good)
    assert any("absolute indexed" in f for f in check_disasm(bad)), \
        check_disasm(bad)
    iotrap = good.replace("rts", "lda\t$c090\n\t rts", 1)
    assert any("I/O-window" in f for f in check_disasm(iotrap)), \
        check_disasm(iotrap)
    print("check-wpuctl-slotio self-test: PASS")
    return 0


def main(argv):
    if "--self-test" in argv or "--selftest" in argv:
        return self_test()
    elf = Path(argv[1]) if len(argv) > 1 else \
        ROOT / "build/bin/maux-llvm/wpuctl.bin.elf"
    objdump = ROOT / "toolchains/.install/llvm-mos-repaired/bin/llvm-objdump"
    if not objdump.exists():
        found = shutil.which("llvm-objdump")
        if not found:
            print("check-wpuctl-slotio: llvm-objdump not found", file=sys.stderr)
            return 2
        objdump = Path(found)
    if not elf.exists():
        print(f"check-wpuctl-slotio: ELF not found: {elf}", file=sys.stderr)
        return 2
    text = subprocess.run(
        [str(objdump), "-d", str(elf)],
        check=True, capture_output=True, text=True,
    ).stdout
    fails = check_disasm(text)
    if fails:
        for f in fails:
            print(f"FAIL {f}", file=sys.stderr)
        return 1
    print(f"check-wpuctl-slotio: PASS ({elf.name}: guest_put/guest_get "
          "use zp-indirect single-access slot I/O; no absolute indexed, "
          "RMW-absolute, or $C0xx absolute accesses)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

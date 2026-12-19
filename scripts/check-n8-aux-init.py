#!/usr/bin/env python3
"""A2-2006: native-80 (N8) aux-half init regression test on a2emu65.

The physical HDMI capture of the direct workstation card shows the native-80
console's aux text page ($0400-$07FF, the even display columns) full of
power-on garbage, with even-column characters missing from the early boot
lines, while post-/etc/rc writes render cleanly in both columns.

The kernel reaches its aux half through N8_AUX_ON (tty5.s): $C073=0 +
80STORE($C001) + PAGE2($C055).  This test pre-seeds BOTH halves with
non-$A0 garbage, leaves $C073=5 (a dirty RamWorks bank selection), runs the
kernel's own clear / character-store / scroll path against the built kernel
image, and asserts that Main $0400-$07FF AND Aux Bank 0 $0400-$07FF are
$A0 afterwards -- the aux initialization the physical boot is missing.

Pre-fix this test FAILS on the aux-half assertion (a2emu65 models the aux
route through RAMWRT only, so a PAGE2-only aux window never touches aux
bank 0).  Post-fix, N8_AUX_ON forces RAMWRT=aux as well and the test passes.
RAMRD deliberately stays out of the window: it would also redirect
instruction fetches for $0200-$BFFF (real //e and a2emu65 alike) away from
the main-resident kernel.  The aux-copy READS of the scroll (N8_SCRL_AUX)
ride 80STORE+PAGE2, which a2emu65 does not model; this test therefore
checks the fill/clear/store WRITE path (the window is the same) and keeps
the expected screen all-$A0 so the result is MMU-agnostic.

Usage:
    scripts/check-n8-aux-init.py --kernel IMAGE --listing LISTING
        [--expect red|green] [--keep]
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

A2EMU = shutil.which("a2emu65")
STUB = 0x0300
HALT = 0x0380
BASE = 0x0400
SIZE = 1024

SYMS = [
    "TTY_CLR_BODY", "TTY_BKND", "TTY_ROWS", "TTY_COLS", "VC_ROW", "VC_COL",
    "VC_ATTR", "VC_ACS", "TTY_DSTBASE", "K_CURBANK", "TTY_WR_CELL",
    "TTY_SCROLL", "TTY_SCRL_TOP", "TTY_SCRL_BOT", "TTY_SCRL_N",
    "N8_STORE",
]


def load_symbols(path):
    text = open(path, errors="replace").read()
    out = {}
    for name in SYMS:
        m = re.search(r"^\s+%s\s+=\s+\$([0-9A-Fa-f]+)" % name, text, re.M)
        if not m:
            raise SystemExit("check-n8-aux-init: symbol %s not in %s" % (name, path))
        out[name] = int(m.group(1), 16)
    return out


def asm(stub, sym):
    def st16(v):
        return bytes([v & 0xFF, v >> 8])

    def lda(v):
        return bytes([0xA9, v & 0xFF])

    def sta(a):
        return bytes([0x8D]) + st16(a)

    code = b""
    # Steady state: 80STORE off, PAGE2 off, RAMWRT main, bank 0.
    code += lda(0x00) + sta(0xC000) + sta(0xC054) + sta(0xC004) + sta(0xC073)
    # Kernel tty/console state as TTY_INIT leaves it for the N8 backend.
    code += lda(0x02) + sta(sym["TTY_BKND"])
    code += lda(0x18) + sta(sym["TTY_ROWS"])
    code += lda(0x50) + sta(sym["TTY_COLS"])
    code += lda(0x00)
    code += sta(sym["VC_ROW"]) + sta(sym["VC_COL"])
    code += sta(sym["VC_ATTR"]) + sta(sym["VC_ACS"])
    code += sta(sym["TTY_DSTBASE"]) + sta(sym["TTY_DSTBASE"] + 1)
    code += sta(sym["K_CURBANK"])
    code += sta(sym["TTY_SCRL_TOP"])
    code += sta(sym["TTY_SCRL_N"])
    code += lda(0x18) + sta(sym["TTY_SCRL_BOT"])
    # The dirty bank the physical chain can leave behind: the clear must not
    # trust it, and must not leave it selected on exit.
    code += lda(0x05) + sta(0xC073)
    # 1. The boot clear: fill BOTH halves with $A0.
    code += b"\x20" + st16(sym["TTY_CLR_BODY"])
    # 2. Scroll one row up: the vacated bottom row is filled with $A0 on
    #    both halves (the fill writes go through the same aux window).
    code += b"\x20" + st16(sym["TTY_SCROLL"])
    # 3. 'E' at (0,0) even half, 'O' at (0,1) main half.
    code += lda(0x00) + sta(sym["VC_ROW"])
    code += lda(ord("E")) + b"\x20" + st16(sym["TTY_WR_CELL"])
    code += lda(0x01) + sta(sym["VC_COL"])
    code += lda(ord("O")) + b"\x20" + st16(sym["TTY_WR_CELL"])
    code += b"\x4C" + st16(HALT)
    return code


def run(kernel, sym, keep):
    tmp = tempfile.mkdtemp(prefix="a2-2006-fixture.")
    try:
        stub = asm(None, sym)
        garbage = bytes([(i * 7 + 0x55) & 0xFF for i in range(SIZE)])
        open(os.path.join(tmp, "stub"), "wb").write(stub)
        open(os.path.join(tmp, "garb"), "wb").write(garbage)
        cmd = [
            A2EMU,
            "--load", "main:0x%04X:%s/stub" % (STUB, tmp),
            "--load", "main:0x2000:%s" % kernel,
            "--load", "main:0x%04X:%s/garb" % (BASE, tmp),
            "--load", "aux0:0x%04X:%s/garb" % (BASE, tmp),
            "--pc", "0x%04X" % STUB,
            "--halt-pc", "0x%04X" % HALT,
            "--max-cycles", "4000000",
            "--dump", "main:0x%04X:%d" % (BASE, SIZE),
            "--dump", "aux0:0x%04X:%d" % (BASE, SIZE),
        ]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("check-n8-aux-init: a2emu65 rc=%d\n%s%s"
                             % (r.returncode, r.stdout, r.stderr))
        dumps = {}
        halt = ""
        for line in r.stdout.splitlines():
            if line.startswith("HALT="):
                halt = line
            m = re.match(r"(main|aux0):\$([0-9A-F]{4}):\s*(.*)$", line)
            if m:
                dumps[m.group(1)] = [int(t, 16) for t in m.group(3).split()]
        if len(dumps.get("main", [])) != SIZE or len(dumps.get("aux0", [])) != SIZE:
            raise SystemExit("check-n8-aux-init: short dump\n" + r.stdout)
        return dumps, halt
    finally:
        if keep:
            print("scratch kept:", tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--listing", required=True)
    ap.add_argument("--expect", choices=("red", "green"), default="green")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    if not A2EMU:
        raise SystemExit("check-n8-aux-init: a2emu65 not on PATH")

    sym = load_symbols(a.listing)
    dumps, halt = run(a.kernel, sym, a.keep)
    main, aux = dumps["main"], dumps["aux0"]

    fails = []

    def expect(label, got, want):
        if got != want:
            fails.append("%s = $%02X, want $%02X" % (label, got, want))

    # TTY_ROW_LO: the 24 rows are 40-byte slices; the bytes between them in
    # the 1 KB aperture are not console cells and keep whatever they held.
    ROWS = [0x00, 0x80, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380,
            0x28, 0xA8, 0x128, 0x1A8, 0x228, 0x2A8, 0x328, 0x3A8,
            0x50, 0xD0, 0x150, 0x1D0, 0x250, 0x2D0, 0x350, 0x3D0]
    cells = [r + c for r in ROWS for c in range(40)]

    expect("aux0[$0400] char E (even col)", aux[0x000], ord("E") | 0x80)
    expect("main[$0400] char O (odd col)", main[0x000], ord("O") | 0x80)
    expect("aux0[$07D0] row 23 re-blank", aux[0x3D0], 0xA0)
    expect("main[$07D0] row 23 re-blank", main[0x3D0], 0xA0)

    want_main = {0x000: ord("O") | 0x80}
    want_aux = {0x000: ord("E") | 0x80}
    bad_m = [(i, main[i]) for i in cells if main[i] != want_main.get(i, 0xA0)]
    bad_a = [(i, aux[i]) for i in cells if aux[i] != want_aux.get(i, 0xA0)]
    if bad_m:
        fails.append("main non-$A0 cells: %d (first $%04X=$%02X)"
                     % (len(bad_m), BASE + bad_m[0][0], bad_m[0][1]))
    if bad_a:
        fails.append("aux0 non-$A0 cells: %d (first $%04X=$%02X)"
                     % (len(bad_a), BASE + bad_a[0][0], bad_a[0][1]))
    b = re.search(r"B=\$([0-9A-F]{2})", halt)
    bank = int(b.group(1), 16) if b else -1
    if bank != 0:
        fails.append("RamWorks bank left at $%02X, want $00" % bank)

    red = bool(fails)
    if a.expect == "red":
        ok = red
        verdict = "REPRODUCED (aux not initialized)" if red else "UNEXPECTED PASS"
    else:
        ok = not red
        verdict = "PASS (main+aux initialized)" if not red else "FAIL"
    print("check-n8-aux-init: %s" % verdict)
    for f in fails:
        print("  !", f)
    print("  halt: %s" % halt)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""A2-2006/A2-2025: native-80 (N8) aux window regression test on a2emu65.

Four probes against the built kernel image:

1. clear  -- the boot clear / scroll fill / even+odd character stores must
   initialize Main AND Aux Bank 0 $0400-$07FF to $A0 (the A2-2006 physical
   symptom: aux left with power-on garbage, even characters missing).
   Pre-A2-2006 the aux half kept its seed; the A2-2006 RAMWRT write window
   fixed it.
2. load   -- N8_LOAD reads a glass cell and saves it in N8_BYTE (main RAM).
   The A2-2024 rejection: with RAMWRT held across that window the N8_BYTE
   store lands in aux bank 0, so the later main read is stale and aux
   $621D is clobbered.  Assert: A/$03FF = the glass byte, main N8_BYTE =
   that byte, aux0 $6200-$62FF untouched.
3. gath   -- VCS_N8GATH gathers the glass row into VCS_ROWBUF (main RAM,
   $0D7D).  Same rejection shape: the ROWBUF stores must stay main and
   aux0 $0D00-$0DFF must be untouched, while the buffer gets the row.
4. tty9   -- TT9_RRN8 gathers into TT9_RBUF ($0D2D): same assertions.

The fixture seeds both halves identically for the read probes, so the
content assertions hold with or without an 80STORE/PAGE2 model in the
emulator (a2emu65 routes aux by RAMRD/RAMWRT only).  The rejection probes
assert what the rework guarantees on every target: no store inside an N8
window reaches main RAM, and aux bank 0 is never a spill buffer.

Usage:
    scripts/check-n8-aux-init.py --kernel IMAGE --listing LISTING
        [--expect red|green] [--probe NAME] [--keep]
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

SYMS = [
    "TTY_CLR_BODY", "TTY_BKND", "TTY_ROWS", "TTY_COLS", "VC_ROW", "VC_COL",
    "VC_ATTR", "VC_ACS", "TTY_DSTBASE", "K_CURBANK", "TTY_WR_CELL",
    "TTY_SCROLL", "TTY_SCRL_TOP", "TTY_SCRL_BOT", "TTY_SCRL_N",
    "N8_LOAD", "N8_BYTE", "VCS_N8GATH", "VCS_ROWBUF", "TT9_RRN8",
    "TT9_RBUF",
]


def _eval_equ(expr):
    """Merlin equates in the listing can be sums of $hex and decimals
    (TT9_RBUF = {{{{$0A00}}+256}+256}+253)."""
    e = expr.replace("{", "").replace("}", "").replace("$", "0x").strip()
    if not re.fullmatch(r"[0-9A-Fa-fxX+\-*/() ]+", e):
        return None
    try:
        return int(eval(e, {"__builtins__": {}}, {}))
    except Exception:
        return None


def load_symbols(path):
    text = open(path, errors="replace").read()
    out = {}
    for name in SYMS:
        m = re.search(r"^\s+%s\s+=\s+\$([0-9A-Fa-f]+)\s*$" % name, text, re.M)
        if m:
            out[name] = int(m.group(1), 16)
            continue
        for m in re.finditer(r"^\s+%s\s+=\s+(.+?)\s*$" % name, text, re.M):
            v = _eval_equ(m.group(1))
            if v is not None:
                out[name] = v
                break
        if name not in out:
            raise SystemExit("check-n8-aux-init: symbol %s not in %s"
                             % (name, path))
    return out


def asm_helpers():
    def st16(v):
        return bytes([v & 0xFF, v >> 8])

    def lda(v):
        return bytes([0xA9, v & 0xFF])

    def sta(a):
        return bytes([0x8D]) + st16(a)

    return st16, lda, sta


def state_setup(sym):
    """The console state TTY_INIT leaves for the N8 backend, plus the dirty
    RamWorks bank the physical chain can leave behind ($C073=5)."""
    st16, lda, sta = asm_helpers()
    code = lda(0x00) + sta(0xC000) + sta(0xC054) + sta(0xC004) + sta(0xC073)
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
    code += lda(0x05) + sta(0xC073)
    return code


def stub_clear(sym):
    st16, lda, sta = asm_helpers()
    code = state_setup(sym)
    code += b"\x20" + st16(sym["TTY_CLR_BODY"])
    code += b"\x20" + st16(sym["TTY_SCROLL"])
    code += lda(0x00) + sta(sym["VC_ROW"])
    code += lda(ord("E")) + b"\x20" + st16(sym["TTY_WR_CELL"])
    code += lda(0x01) + sta(sym["VC_COL"])
    code += lda(ord("O")) + b"\x20" + st16(sym["TTY_WR_CELL"])
    return code + b"\x4C" + st16(HALT)


def stub_load(sym):
    st16, lda, sta = asm_helpers()
    code = state_setup(sym)
    code += b"\x20" + st16(sym["N8_LOAD"])
    code += sta(0x03FF)                    # the returned A
    return code + b"\x4C" + st16(HALT)


def stub_gath(sym):
    st16, _, _ = asm_helpers()
    code = state_setup(sym)
    code += b"\x20" + st16(sym["VCS_N8GATH"])
    return code + b"\x4C" + st16(HALT)


def stub_tty9(sym):
    st16, _, _ = asm_helpers()
    code = state_setup(sym)
    code += b"\x20" + st16(sym["TT9_RRN8"])
    return code + b"\x4C" + st16(HALT)


def garbage(n, first):
    return bytes([(i * 7 + first) & 0xFF for i in range(n)])


def rowpat():
    """A distinct byte per glass cell, identical in both halves."""
    return bytes([(0x40 + i) & 0xFF for i in range(64)])


ROWS = [0x00, 0x80, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380,
        0x28, 0xA8, 0x128, 0x1A8, 0x228, 0x2A8, 0x328, 0x3A8,
        0x50, 0xD0, 0x150, 0x1D0, 0x250, 0x2D0, 0x350, 0x3D0]


def probe_clear(sym):
    loads = [("main", BASE, garbage(1024, 0x55)), ("aux0", BASE, garbage(1024, 0x55))]
    dumps = [("main", BASE, 1024), ("aux0", BASE, 1024)]

    def check(d):
        main = d[("main", BASE)]
        aux = d[("aux0", BASE)]
        cells = [r + c for r in ROWS for c in range(40)]
        checks = [
            ("aux0[$0400] char E (even col)", aux[0x000], ord("E") | 0x80),
            ("main[$0400] char O (odd col)", main[0x000], ord("O") | 0x80),
            ("aux0[$07D0] row 23 re-blank", aux[0x3D0], 0xA0),
            ("main[$07D0] row 23 re-blank", main[0x3D0], 0xA0),
        ]
        want_m = {0x000: ord("O") | 0x80}
        want_a = {0x000: ord("E") | 0x80}
        bad_m = [(i, main[i]) for i in cells if main[i] != want_m.get(i, 0xA0)]
        bad_a = [(i, aux[i]) for i in cells if aux[i] != want_a.get(i, 0xA0)]
        if bad_m:
            checks.append(("main row cells not $A0 (%d, first $%04X)"
                           % (len(bad_m), BASE + bad_m[0][0]), bad_m[0][1], 0xA0))
        if bad_a:
            checks.append(("aux0 row cells not $A0 (%d, first $%04X)"
                           % (len(bad_a), BASE + bad_a[0][0]), bad_a[0][1], 0xA0))
        return checks

    return stub_clear(sym), loads, dumps, check


def probe_load(sym):
    # N8_BYTE lives inside the flat kernel image: derive its page from the
    # listing so kernel layout changes do not break the aux0 spill check.
    page = sym["N8_BYTE"] & 0xFF00
    loads = [
        ("main", BASE, bytes([0xC5]) * 64),
        ("aux0", BASE, bytes([0xC5]) * 64),
        ("main", sym["N8_BYTE"], bytes([0x11])),
        ("aux0", page, bytes([0x00]) * 256),
    ]
    dumps = [("main", 0x03FF, 1), ("main", sym["N8_BYTE"], 1),
             ("aux0", page, 256)]

    def check(d):
        ret = d[("main", 0x03FF)][0]
        main = d[("main", sym["N8_BYTE"])][0]
        aux = d[("aux0", page)]
        off = sym["N8_BYTE"] - page
        checks = [
            ("N8_LOAD returns the glass byte", ret, 0xC5),
            ("main N8_BYTE updated", main, 0xC5),
            ("aux0 $%04X untouched" % sym["N8_BYTE"], aux[off], 0x00),
        ]
        bad = [i for i, v in enumerate(aux) if v != 0x00]
        if bad:
            checks.append(("aux0 $%04X-$%04X clobbered (%d bytes, first $%04X)"
                           % (page, page + 0xFF, len(bad), page + bad[0]),
                           aux[bad[0]], 0x00))
        return checks

    return stub_load(sym), loads, dumps, check


def probe_gath(sym):
    loads = [
        ("main", BASE, rowpat()), ("aux0", BASE, rowpat()),
        ("aux0", 0x0D00, bytes([0xAA]) * 256),
        ("main", sym["VCS_ROWBUF"], bytes([0x55]) * 128),
    ]
    dumps = [("main", sym["VCS_ROWBUF"], 128), ("aux0", 0x0D00, 256)]

    def check(d):
        buf = d[("main", sym["VCS_ROWBUF"])]
        aux = d[("aux0", 0x0D00)]
        checks = [
            ("ROWBUF[0] gathered from the glass", buf[0], 0x40),
            ("ROWBUF[2] gathered from the glass", buf[2], 0x41),
        ]
        bad = [i for i, v in enumerate(aux) if v != 0xAA]
        if bad:
            checks.append(("aux0 $0D00-$0DFF clobbered (%d bytes, first $%04X)"
                           % (len(bad), 0x0D00 + bad[0]), aux[bad[0]], 0xAA))
        return checks

    return stub_gath(sym), loads, dumps, check


def probe_tty9(sym):
    loads = [
        ("main", BASE, rowpat()), ("aux0", BASE, rowpat()),
        ("aux0", 0x0D00, bytes([0xAA]) * 256),
        ("main", sym["TT9_RBUF"], bytes([0x55]) * 128),
    ]
    dumps = [("main", sym["TT9_RBUF"], 128), ("aux0", 0x0D00, 256)]

    def check(d):
        buf = d[("main", sym["TT9_RBUF"])]
        aux = d[("aux0", 0x0D00)]
        checks = [
            ("TT9_RBUF[0] gathered from the glass", buf[0], 0x40),
            ("TT9_RBUF[1] gathered from the glass", buf[1], 0x40),
            ("TT9_RBUF[2] gathered from the glass", buf[2], 0x41),
        ]
        bad = [i for i, v in enumerate(aux) if v != 0xAA]
        if bad:
            checks.append(("aux0 $0D00-$0DFF clobbered (%d bytes, first $%04X)"
                           % (len(bad), 0x0D00 + bad[0]), aux[bad[0]], 0xAA))
        return checks

    return stub_tty9(sym), loads, dumps, check


PROBES = {
    "clear": probe_clear,
    "load": probe_load,
    "gath": probe_gath,
    "tty9": probe_tty9,
}


def run_emu(kernel, tmp, stub, loads, dumps):
    open(os.path.join(tmp, "stub"), "wb").write(stub)
    cmd = [A2EMU, "--load", "main:0x%04X:%s/stub" % (STUB, tmp),
           "--load", "main:0x2000:%s" % kernel,
           "--pc", "0x%04X" % STUB, "--halt-pc", "0x%04X" % HALT,
           "--max-cycles", "4000000"]
    for n, (region, addr, data) in enumerate(loads):
        path = os.path.join(tmp, "seed%d" % n)
        open(path, "wb").write(data)
        cmd += ["--load", "%s:0x%04X:%s" % (region, addr, path)]
    for region, addr, ln in dumps:
        cmd += ["--dump", "%s:0x%04X:%d" % (region, addr, ln)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit("check-n8-aux-init: a2emu65 rc=%d\n%s%s"
                         % (r.returncode, r.stdout, r.stderr))
    out, halt = {}, ""
    for line in r.stdout.splitlines():
        if line.startswith("HALT="):
            halt = line
        m = re.match(r"(main|aux0):\$([0-9A-F]{4}):\s*(.*)$", line)
        if m:
            out[(m.group(1), int(m.group(2), 16))] = bytes(
                int(t, 16) for t in m.group(3).split())
    for region, addr, ln in dumps:
        if len(out.get((region, addr), b"")) != ln:
            raise SystemExit("check-n8-aux-init: short dump %s $%04X\n%s"
                             % (region, addr, r.stdout))
    return halt, out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--listing", required=True)
    ap.add_argument("--expect", choices=("red", "green"), default="green")
    ap.add_argument("--probe", choices=sorted(PROBES))
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    if not A2EMU:
        raise SystemExit("check-n8-aux-init: a2emu65 not on PATH")

    sym = load_symbols(a.listing)
    names = [a.probe] if a.probe else sorted(PROBES)
    fails = []
    for name in names:
        stub, loads, dumps, check = PROBES[name](sym)
        tmp = tempfile.mkdtemp(prefix="a2-2006-%s." % name)
        try:
            halt, out = run_emu(a.kernel, tmp, stub, loads, dumps)
        finally:
            if a.keep:
                print("scratch kept:", tmp)
            else:
                shutil.rmtree(tmp, ignore_errors=True)
        b = re.search(r"B=\$([0-9A-F]{2})", halt)
        bank = int(b.group(1), 16) if b else -1
        fails += ["%s: %s = $%02X, want $%02X" % (name, label, got, want)
                  for label, got, want in check(out) if got != want]
        if bank != 0:
            fails.append("%s: RamWorks bank left at $%02X, want $00"
                         % (name, bank))
        print("  %-5s halt: %s" % (name, halt))
    red = bool(fails)
    if a.expect == "red":
        ok = red
        verdict = "REPRODUCED (%d failing checks)" % len(fails) if red \
            else "UNEXPECTED PASS"
    else:
        ok = not red
        verdict = "PASS (all probes)" if not red else "FAIL"
    print("check-n8-aux-init: %s" % verdict)
    for f in fails:
        print("  !", f)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Reconstruct the hardware-stack frames at the deepest interrupt from a MAME timeline.

  scripts/stack-frames.py TIMELINE.tsv[.gz] [--listing MAUXPLAY.SYSTEM_Output.txt] [--lbl VRES.lbl]

TIMELINE is a harness timeline.tsv captured with a page-1 write tap, ideally
the whole stack page (A2_TIMELINE=STK:0140:C0, A2_TIMELINE_BOOT=1,
A2_TIMELINE_REGISTERS=1, as cmd/a2test's maux-minix case does). The tap logs
every main (ALTZP=0) write to the page with the writing PC.

It finds IRQ entries (three pushes by the interrupted PC followed by the
MAIN_IRQ_SHIM's first push, PC $2990 by default) and reports, for the
deepest one, the last value written to each stack byte from $01FF down to
the entry: return-address pairs pushed by JSR (two consecutive writes by the
same PC) are folded into one frame "ret $XXXX by $PPPP". With --listing (a
merlin32 -v1 play listing) and/or --lbl (an ld65 -Ln label file) each PC is
annotated with the nearest preceding label. Also prints the deepest write
and the margin over $0180 (A2-603 capability feedback).

Caveat: code running in the Bank-59 image (RAMRD = aux, $0200-$B7CF) has no
symbols here; kernel-listing names printed for those PCs do not apply.
"""
import argparse
import bisect
import csv
import gzip
import pathlib
import re
import sys

SHIM = 0x2990


P1 = [(0x0100, "COPYIN_ENTRY"), (0x0140, "P1_VTAB"), (0x0148, "P1_MAINCALL"),
      (0x0168, "P1_AUXCALL"), (0x0178, "P1 spare"), (0x0180, "stack")]


def labels(listing, lbl):
    """Kernel listing labels, then VRES labels (which win inside VRES's
    $1000-$12FF, where playtestb.s's bank-1 equates would otherwise show),
    then the fixed page-1 windows (which win below $0200)."""
    out = []
    if listing:
        # A2-622 (A2-616 N-f): the listing's $1000-$12FF names are
        # playtestb.s bank-1 equates, never VRES code: always drop them.
        for m in re.finditer(r"^\s+(\w+)\s+=\s+\$([0-9A-F]{4})\s*$",
                             open(listing, errors="replace").read(), re.M):
            a = int(m.group(2), 16)
            if not 0x1000 <= a < 0x1300:
                out.append((a, m.group(1)))
    if lbl:
        for line in open(lbl):
            p = line.split()
            if len(p) >= 3:
                a, n = int(p[1], 16), p[2].lstrip(".")
                if not 0x1000 <= a < 0x1300 or n[:1].islower() or n.startswith(("VSEG", "VREQ")):
                    out.append((a, n))
    out.append((0x1000, "VRES"))  # A2-622: VRES-window base, never a kernel name
    out.append((0x1300, "MAIN_1300"))  # end of the VRES window
    out = [(a, n) for a, n in out if a >= 0x0200] + P1
    out.sort()
    return out


def name(labs, pc):
    if not labs:
        return ""
    i = bisect.bisect_right([a for a, _ in labs], pc) - 1
    if i < 0 or pc - labs[i][0] > 0x400:
        return ""
    a, n = labs[i]
    return f" ({n}+${pc - a:X})" if pc != a else f" ({n})"


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("timeline")
    ap.add_argument("--listing")
    ap.add_argument("--lbl")
    ap.add_argument("--event", default="STK")
    ap.add_argument("--shim", default=f"{SHIM:04X}", help="IRQ shim entry PC (hex)")
    a = ap.parse_args(argv)
    op = gzip.open if a.timeline.endswith(".gz") else open
    rows = [r for r in csv.DictReader(op(a.timeline, "rt"), delimiter="\t")
            if r["event"] == a.event]
    shim = int(a.shim, 16)
    w = [(float(r["emulated_seconds"]), int(r["address"], 16), int(r["value"], 16),
          int(r["pc"], 16)) for r in rows]
    entries = [i for i in range(len(w) - 3)
               if w[i + 3][3] == shim and w[i][3] == w[i + 1][3] == w[i + 2][3]]
    if not entries:
        sys.exit("stack-frames: no IRQ entry found (is the tap on the stack page?)")
    deep = min(entries, key=lambda i: w[i][1])
    if a.lbl is None:  # A2-622 (A2-616 N-f): VRES labels by default
        dflt = pathlib.Path(__file__).resolve().parent.parent / "build/maux-vfs/vfsmaux.lbl"
        if dflt.is_file():
            a.lbl = str(dflt)
            print(f"note: VRES labels from {dflt} (default; pass --lbl to override)")
        else:
            print("note: no --lbl and no build/maux-vfs/vfsmaux.lbl: $1000-$12FF PCs are unlabelled")
    labs = labels(a.listing, a.lbl)
    t0, a0, _, pc0 = w[deep]
    post = [x for x in w if x[1] >= 0x180]
    lo = min(post, key=lambda x: x[1])
    print(f"deepest write ${lo[1]:04X} ({0x200 - lo[1]} B deep, {lo[1] - 0x180} B above $0180) "
          f"by pc ${lo[3]:04X}{name(labs, lo[3])} at t={lo[0]:.6f}")
    print(f"deepest IRQ entry: first push ${a0:04X} at t={t0:.6f}, interrupted pc ${pc0:04X}"
          f"{name(labs, pc0)}; static worst with a 42 B path A: ${a0 - 41:04X}")
    last = {}
    for t, addr, val, pc in w[:deep]:
        last[addr] = (val, pc)
    print("frames ($01FF down to the IRQ entry; 'ret' = a JSR's return-address pair):")
    addr = 0x1FF
    while addr > a0:
        if addr not in last:
            print(f"  ${addr:04X}  (no write seen: outside the tap)")
            addr -= 1
            continue
        v, pc = last[addr]
        if addr - 1 > a0 and addr - 1 in last and last[addr - 1][1] == pc:
            lov = last[addr - 1][0]
            ret = (v << 8 | lov) + 1
            print(f"  ${addr:04X}-${addr - 1:04X}  ret ${ret:04X}{name(labs, ret)}  by ${pc:04X}{name(labs, pc)}")
            addr -= 2
        else:
            print(f"  ${addr:04X}        push ${v:02X}  by ${pc:04X}{name(labs, pc)}")
            addr -= 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

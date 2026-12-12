#!/usr/bin/env python3
"""test_a2947_analyze.py -- the A2-947 analyzer's host self-test (0 boots).

Writes a synthetic A2_PROFILE trace under build/a2947-selftest/ (main-RAM
kernel code in window 1, aux-bank code in window 2), runs
scripts/a2947-analyze.py on it and checks the windows, the bank inference,
the per-bank tool binding and the ranked artifacts.  Also checks that a
missing trace is refused.  No MAME, no card.

usage: test_a2947_analyze.py [--quiet]
exit:  0 = every case behaved; 1 = a case did not
"""
import json
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
ANALYZE = os.path.join(HERE, "a2947-analyze.py")
DIR = os.path.join(ROOT, "build", "a2947-selftest")

# a kernel loop in main RAM, then the same shape in RamWorks bank 4
KERNEL_LOOP = [
    (0x9163, 0xAD, "lda $9163"),   # SER_POLL
    (0x9166, 0x8D, "sta $9166"),
    (0x9169, 0x4C, "jmp $9163"),
]
TOOL_LOOP = [
    (0x0803, 0xA9, "lda #$00"),
    (0x0805, 0x85, "sta $60"),
    (0x0807, 0x4C, "jmp $0803"),
]


def insn(cyc, pc, op, disasm, sp=0xFD):
    return "%d|%X|0|0|0|%X|30|0|0 %04X: %s\n" % (cyc, op, sp, pc, disasm)


def write_trace(path):
    out = ["@S lcbank2=0 lcram=0 ramrd=0 ramwrt=0 intcx=0 altzp=0 slotc3=0 "
           "store80=0 page2=0 hires=0 rwbank=0\n"]
    cyc = 1000
    out.append("@W %d 37C 1\n" % cyc)                       # window 1 opens
    for pc, op, dis in KERNEL_LOOP * 4:                     # main RAM
        cyc += 6
        out.append(insn(cyc, pc, op, dis))
    cyc += 6
    out.append("@W %d 37C 2\n" % cyc)                       # window 1 closes
    out.append("@W %d C003 0\n" % (cyc + 2))                # RAMRD = aux
    out.append("@W %d C073 4\n" % (cyc + 3))                # RamWorks bank 4
    cyc += 4
    out.append("@W %d 37C 3\n" % cyc)                       # window 2 opens
    for pc, op, dis in TOOL_LOOP * 8:                       # aux.b04
        cyc += 5
        out.append(insn(cyc, pc, op, dis, sp=0xF3))
    cyc += 5
    out.append("@W %d 37C 4\n" % cyc)                       # window 2 closes
    open(path, "w").write("".join(out))


def main():
    quiet = "--quiet" in sys.argv
    shutil.rmtree(DIR, ignore_errors=True)
    run = os.path.join(DIR, "run1")
    os.makedirs(run)
    write_trace(os.path.join(run, "trace"))
    cases = 0
    bad = 0

    r = subprocess.run([sys.executable, "-I", "-B", ANALYZE, "--dir", DIR,
                        "--run", "run1", "--quiet"],
                       capture_output=True, text=True)
    cases += 1
    if r.returncode != 0:
        bad += 1
        print("FAIL analyzer exited %d:\n%s" % (r.returncode, r.stdout + r.stderr))
    ranked = os.path.join(run, "windows", "ranked.json")
    if not os.path.exists(ranked):
        bad += 1
        print("FAIL no ranked.json")
    else:
        doc = json.load(open(ranked))
        got = [w["kernel"] for w in doc["windows"]]
        cases += 1
        if got != [0, 1]:
            bad += 1
            print("FAIL windows %s, want [0, 1]" % got)
        elif not quiet:
            print("ok   two windows found, both closed")
        cases += 1
        if "aux.b04" not in (doc.get("bank_tool") or {}):
            bad += 1
            print("FAIL the aux bank was not inferred: %s" % (doc.get("bank_tool") or {}))
        elif not quiet:
            print("ok   aux.b04 attributed to the window's tool")
        cases += 1
        w0 = doc["windows"][0]
        names = [f["name"] for f in w0.get("top_flat") or []]
        if not any(n in ("SER_POLL", "SER_TXBYTE") for n in names):
            bad += 1
            print("FAIL window 0 has no kernel symbols: %s" % names)
        elif not quiet:
            print("ok   window 0's cycles land on the kernel symbols")
        cases += 1
        if not os.path.exists(os.path.join(run, "windows", "w00.trace")):
            bad += 1
            print("FAIL no per-window slice was written")
        elif not quiet:
            print("ok   per-window slices are written")
        md = open(os.path.join(run, "windows", "ranked.md")).read()
        cases += 1
        if "window 0" not in md or "contexts:" not in md:
            bad += 1
            print("FAIL ranked.md is missing its sections")
        elif not quiet:
            print("ok   ranked.md has the per-window and whole-trace sections")

    os.remove(os.path.join(run, "trace"))
    r = subprocess.run([sys.executable, "-I", "-B", ANALYZE, "--dir", DIR,
                        "--run", "run1", "--quiet"],
                       capture_output=True, text=True)
    cases += 1
    if r.returncode == 0:
        bad += 1
        print("FAIL a missing trace was accepted")
    elif not quiet:
        print("ok   a missing trace is refused")

    shutil.rmtree(DIR, ignore_errors=True)
    print("test_a2947_analyze: %s (%d cases)" % ("PASS" if bad == 0 else "FAIL", cases))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

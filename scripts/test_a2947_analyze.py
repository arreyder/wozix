#!/usr/bin/env python3
"""test_a2947_analyze.py -- the A2-947/A2-953 analyzer's host self-test (0 boots).

Writes a synthetic A2_PROFILE trace under build/a2947-selftest/ (main-RAM
kernel code in the even windows, aux-bank code in the odd ones), runs
scripts/a2947-analyze.py on it and checks the windows, the bank inference,
the per-bank tool binding and the ranked artifacts.  Also checks that a
missing trace is refused, and (A2-953) that --variant picks the window table
and that a --tree with no symbols degrades instead of crashing.  No MAME, no
card.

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

# a kernel loop in main RAM, then the same shape in a RamWorks bank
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


def write_trace(path, nwindows=2):
    """A synthetic trace with `nwindows` mark windows: window 0 is a kernel
    loop in main RAM, window 1 is a tool loop in RamWorks bank 4, and the
    later windows alternate so the a2953 table (8 windows) has something to
    slice."""
    out = ["@S lcbank2=0 lcram=0 ramrd=0 ramwrt=0 intcx=0 altzp=0 slotc3=0 "
           "store80=0 page2=0 hires=0 rwbank=0\n"]
    cyc = 1000
    for k in range(nwindows):
        bank = 4 + k // 2
        if k % 2 == 1:
            out.append("@W %d C003 0\n" % (cyc + 1))        # RAMRD = aux
            out.append("@W %d C073 %d\n" % (cyc + 2, bank))  # RamWorks bank
            cyc += 3
        out.append("@W %d 37C %X\n" % (cyc, 2 * k + 1))     # window k opens (mark values are HEX in the trace)
        if k % 2 == 0:
            for pc, op, dis in KERNEL_LOOP * 4:             # main RAM
                cyc += 6
                out.append(insn(cyc, pc, op, dis))
        else:
            for pc, op, dis in TOOL_LOOP * 8:               # aux.b0N
                cyc += 5
                out.append(insn(cyc, pc, op, dis, sp=0xF3))
        cyc += 5
        out.append("@W %d 37C %X\n" % (cyc, 2 * k + 2))     # window k closes
    open(path, "w").write("".join(out))


# The synthetic kernel loop's symbols: a hermetic label file, so the test does
# not depend on the tree's own build (A2-1068).  $9163/$9166 are the trace's
# main-RAM kernel PCs.
KERNEL_LBL = "al 9163 .SER_POLL\nal 9166 .SER_TXBYTE\n"


def run_analyze(run, extra=()):
    return subprocess.run([sys.executable, "-I", "-B", ANALYZE, "--dir", DIR,
                           "--run", run, "--quiet",
                           "--kernel-lbl", os.path.join(DIR, "kernel.lbl")] + list(extra),
                          capture_output=True, text=True)


def windows_of(run):
    return [w["kernel"] for w in json.load(open(os.path.join(run, "windows", "ranked.json")))["windows"]]


def main():
    quiet = "--quiet" in sys.argv
    shutil.rmtree(DIR, ignore_errors=True)
    run = os.path.join(DIR, "run1")
    os.makedirs(run)
    open(os.path.join(DIR, "kernel.lbl"), "w").write(KERNEL_LBL)
    write_trace(os.path.join(run, "trace"))
    cases = 0
    bad = 0

    r = run_analyze("run1")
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
        cases += 1
        if doc.get("variant") != "a2947":
            bad += 1
            print("FAIL the default variant is %r" % doc.get("variant"))
        elif not quiet:
            print("ok   the default variant is a2947")

    # A2-953: the same trace, the eight-window table
    write_trace(os.path.join(run, "trace"), nwindows=8)
    r = run_analyze("run1", ["--variant", "a2953"])
    cases += 1
    if r.returncode != 0:
        bad += 1
        print("FAIL a2953 analyzer exited %d:\n%s" % (r.returncode, r.stdout + r.stderr))
    else:
        got = windows_of(run)
        cases += 1
        if got != [0, 1, 2, 3, 4, 5, 6, 7]:
            bad += 1
            print("FAIL a2953 windows %s, want [0..7]" % got)
        elif not quiet:
            print("ok   a2953 slices eight windows")
        doc = json.load(open(ranked))
        cases += 1
        if doc.get("variant") != "a2953":
            bad += 1
            print("FAIL the variant was not recorded: %r" % doc.get("variant"))
        elif not quiet:
            print("ok   the variant is recorded in ranked.json")

    # ... and the six-window table must not name the extra two: the analyzer
    # slices every window the trace has, but only a2947's table knows the
    # first six names
    r = run_analyze("run1")
    cases += 1
    if r.returncode != 0:
        bad += 1
        print("FAIL a2947 on the 16-mark trace exited %d" % r.returncode)
    else:
        got = windows_of(run)
        cases += 1
        if got != [0, 1, 2, 3, 4, 5, 6, 7]:
            bad += 1
            print("FAIL a2947 windows %s, want every mark pair [0..7]" % got)
        elif not quiet:
            print("ok   a2947 slices every window in the trace")
        names = [w["name"] for w in json.load(open(ranked))["windows"]]
        cases += 1
        if names[:6] != ["lsx /", "lsx /bin", "stat x10", "cksum motd+lsx",
                         "msh -c dispatch", "a2xterm session"] or names[6] != "window 6":
            bad += 1
            print("FAIL a2947's window names: %s" % names)
        elif not quiet:
            print("ok   a2947 names only its six windows")
        r = run_analyze("run1", ["--variant", "a2953"])
        names = [w["name"] for w in json.load(open(ranked))["windows"]]
        cases += 1
        if names[6] != "lsslot" or names[7] != "w5100ctl status":
            bad += 1
            print("FAIL a2953's window names: %s" % names)
        elif not quiet:
            print("ok   a2953 names the lsslot and w5100ctl windows")

    # A2-953: a --tree with no symbols must degrade, not crash -- an A/B run
    # against a tree that has not been built yet is a common first attempt
    r = run_analyze("run1", ["--variant", "a2953", "--tree", os.path.join(DIR, "empty-tree")])
    cases += 1
    if r.returncode != 0:
        bad += 1
        print("FAIL a tree with no symbols exited %d:\n%s" % (r.returncode, r.stdout + r.stderr))
    elif not quiet:
        print("ok   a --tree with no symbols still analyzes (no tool binding)")

    os.remove(os.path.join(run, "trace"))
    r = run_analyze("run1")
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

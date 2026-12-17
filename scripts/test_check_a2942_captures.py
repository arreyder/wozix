#!/usr/bin/env python3
"""Host test for scripts/check-a2942-captures.py (A2-942).

Builds a synthetic run directory that satisfies every check, runs the checker
over it, then mutates the evidence one way at a time and requires the checker
to fail on the intended check.  Catches checker bugs at 0 MAME boots.

usage: test_check_a2942_captures.py
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKER = os.path.join(HERE, "check-a2942-captures.py")
SHA = "ab4f16062f5c4a66962c0efd2ec77d54d6dc9d90d9d157b7afaadd129279d23f"


def build(dirname):
    os.makedirs(dirname, exist_ok=True)
    tr = []
    tr.append("[ OK ] Mounted / (minix v2, read-write)\n")
    tr.append("[ OK ] Console: 80 columns\n")
    tr.append("[ OK ] Driver nsc: no clock found\n")
    tr.append("[ OK ] Starting /bin/msh\n")
    tr.append("msh$ \n")
    tr.append("PROMO-BOOT-OK\n")
    tr.append("P01\n")
    tr.append("Wozix apple2e 1.0 1.0 65c02\n")
    tr.append("P02\n")
    tr.append("CPU      65C02 (required by this Wozix build)\n")
    tr.append("ROM      IIe enhanced ($FBB3=06 $FBC0=E0)\n")
    tr.append("banks    127 total, 36 free, 6 lazy (SYS_KSTAT)\n")
    tr.append("slot 1   none\n")
    tr.append("slot 2   Super Serial Card\n")
    tr.append("slot 3   internal 80-column ROM (not scanned)\n")
    tr.append("slot 7   SmartPort\n")
    tr.append("P03\n")
    tr.append("[ OK ] Driver nsc: no clock found\n")
    tr.append("P04\n")
    tr.append("ProcBanks:      3072        384       2176        512       2688  (6/48 banks)\n")
    tr.append("P05\n")
    tr.append("/ 16384 2866 13518 18% /\n")
    tr.append("P06\n")
    tr.append("184\n")
    tr.append("PROMO-DONE\n")
    tr.append("sync\n")
    tr.append("shutdown\n")
    tr.append("System halted -- it is safe to reset.\n")
    with open(os.path.join(dirname, "transcript.txt"), "w") as f:
        f.write("".join(tr))
    with open(os.path.join(dirname, "summary.txt"), "w") as f:
        f.write("frames=900 why=halt seen boots=1 card-sha %s\n" % SHA)
    with open(os.path.join(dirname, "postrun.txt"), "w") as f:
        f.write("fsck.minix rc 0\n")
        f.write("a2minix fsck rc 0\n")
        f.write("block0 identical\n")
        f.write("promoted image identical\n")
    return dirname


def run_checker(dirname):
    out = subprocess.run([sys.executable, CHECKER, dirname, "--expect-sha", SHA],
                         capture_output=True, text=True)
    return out.returncode, out.stdout + out.stderr


def expect_fail(name, mutate, want):
    tmp = tempfile.mkdtemp(prefix="a2942-bad-")
    try:
        build(tmp)
        mutate(tmp)
        rc, text = run_checker(tmp)
        fails = [l for l in text.splitlines() if l.startswith("FAIL")]
        if rc == 0 or not fails:
            print("FAIL %s: the checker still passed: %s" % (name, text.strip().splitlines()[-3:]))
            return False
        if want not in "\n".join(fails):
            print("FAIL %s: failed, but not on the intended check: %s" % (name, fails[:3]))
            return False
        print("ok   %s: %s" % (name, fails[0]))
        return True
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    ok = True
    good = tempfile.mkdtemp(prefix="a2942-good-")
    try:
        build(good)
        rc, text = run_checker(good)
        if rc != 0:
            print("FAIL the synthetic clean run did not pass:")
            print(text)
            ok = False
        else:
            print("ok   the synthetic clean run passes (%d checks, 0 failed)"
                  % int(re.search(r"(\d+) checks", text).group(1)))
    finally:
        shutil.rmtree(good, ignore_errors=True)

    def mutate_text(rel, old, new):
        def m(d):
            p = os.path.join(d, rel)
            s = open(p).read()
            assert old in s, "mutation target missing in %s: %r" % (rel, old)
            open(p, "w").write(s.replace(old, new, 1))
        return m

    ok &= expect_fail("a missing marker", mutate_text("transcript.txt", "P04\n", ""), "P04")
    ok &= expect_fail("a missing driver line",
                      mutate_text("transcript.txt", "[ OK ] Driver nsc: no clock found\n", ""),
                      "nsc.drv loaded")
    ok &= expect_fail("a false-positive Uthernet",
                      mutate_text("transcript.txt", "slot 1   none\n", "slot 1   Uthernet II (W5100)\n"),
                      "false-positive Uthernet")
    ok &= expect_fail("a wrong /bin count", mutate_text("transcript.txt", "184\n", "183\n"),
                      "lsx -l /bin")
    ok &= expect_fail("a [FAIL] line",
                      mutate_text("transcript.txt", "PROMO-DONE\n", "PROMO-DONE\n[FAIL] Services\n"),
                      "nothing printed [FAIL]")
    ok &= expect_fail("an unexpected reboot",
                      mutate_text("summary.txt", "boots=1", "boots=3"),
                      "exactly one boot")
    ok &= expect_fail("a run stopped on a cap",
                      mutate_text("summary.txt", "why=halt seen", "why=wall cap"),
                      "stopped on the halt")
    ok &= expect_fail("a wrong card sha",
                      mutate_text("summary.txt", SHA, "0" * 64),
                      "pinned sha")
    ok &= expect_fail("fsck not clean",
                      mutate_text("postrun.txt", "fsck.minix rc 0", "fsck.minix rc 1"),
                      "fsck.minix -f after the run")

    print("test_check_a2942_captures: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

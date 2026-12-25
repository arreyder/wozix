#!/usr/bin/env python3
"""Host test for scripts/check-a2940-captures.py (A2-940 boot 1).

Builds a completely synthetic run directory that satisfies every check, runs
the checker over it, then mutates the evidence one way at a time and requires
the checker to fail on the intended check.  Catches checker bugs at 0 MAME
boots, so a check fix never costs a card boot.

usage: test_check_a2940_captures.py
"""
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKER = os.path.join(HERE, "check-a2940-captures.py")

spec = importlib.util.spec_from_file_location("a2940_check", CHECKER)
check = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = check
spec.loader.exec_module(check)

BIN_COUNT = 184


def build(dirname):
    os.makedirs(dirname, exist_ok=True)
    tr = []
    tr.append("booting 1 in 3 s: 1/2 boot, other menu\n")
    tr.append("opts> nodrv=nsc_\n")
    tr.append("[ OK ] Mounted / (minix v2, read-write)\n")
    tr.append("[ OK ] Driver nsc: off\n")
    tr.append("[ OK ] Starting /bin/msh\n")
    tr.append("msh$\n")
    tr.append("CDX92Y3\n")
    tr.append("CDX2Y\n")
    tr.append("CT923Y\n")
    tr.append("AFTERU\n")
    tr.append("HM923Z\n")
    tr.append("SS923W\n")
    tr.append("SSO923W\n")
    tr.append("DL923\n")
    tr.append("SW923\n")
    tr.append("3 1 -3 -1\n")
    tr.append("123 45\n")
    tr.append("32767 -32768 15\n")
    tr.append("RC=0\n")
    tr.append(" PID S BANK PPID COMMAND\n")
    tr.append("ProcBanks:  ... (6/48 banks)\n")
    tr.append("Filesystem 1K-blocks Used Available Use% Mounted-on\n")
    tr.append("/ 16384 2866 13518 18% /\n")
    tr.append("%d\n" % BIN_COUNT)
    tr.append("DRV-LINE=[ OK ] Driver nsc: off\n")
    tr.append("SOAK-BEGIN\n")
    tr.append("BASE-PB=  ProcBanks: ...\n")
    tr.append("BASE-PS=2\n")
    tr.append("NEST-LEVEL-1\n")
    tr.append("NEST-LEVEL-2\n")
    tr.append("NEST-LEVEL-3\n")
    tr.append("N3-C7-RC=7\n")
    tr.append("NEST-LEVEL-3-DONE\n")
    tr.append("N1-RC=0\n")
    tr.append("C3-RC=3\n")
    tr.append("CMD-RC=0\n")
    tr.append("NEST-VAR=soakenv\n")
    tr.append("NEST-DONE\n")
    tr.append("CHURN-BEGIN\n")
    tr.append("CHURN-COUNT=10\n")
    for n in (0, 5, 9):
        body = check.enc_console(b"CHUNK-%d\n" % n)
        tr.append("%d %d /tmp/churn/f%d\n" % (check.posix_cksum(body), len(body), n))
    tr.append("CHURN-CKSUM-DONE\n")
    tr.append("CMP-RC=0\n")
    tr.append("CHURN-LEFT=0\n")
    tr.append("CHURN-DONE\n")
    tr.append("STACK-RC=0\n")
    tr.append("TELEM-DONE\n")
    tr.append("SOAK-END\n")
    tr.append("sync\n")
    tr.append("shutdown\n")
    tr.append("System halted -- it is safe to reset.\n")
    with open(os.path.join(dirname, "transcript.txt"), "w") as f:
        f.write("".join(tr))

    # mem's dump: 16 bytes a line over the full 800 B $BCE0-$BFFF window; the
    # first nonzero at $BDC0 (576 bytes touched, the A2-926 measurement's
    # shape). A live nonzero ABI mailbox row at $BCD0 is included to prove it
    # is ignored (A2-3676 moved the fixed page there; A2-3700 scans $BCE0+).
    dump = ["BCD0: %s" % " ".join(["AA"] * 16)]
    for i in range(0, 0x320, 16):
        addr = 0xBCE0 + i
        if addr < 0xBDC0:
            dump.append("%04X: %s" % (addr, " ".join(["00"] * 16)))
        elif addr == 0xBDC0:
            dump.append("%04X: 01 %s" % (addr, " ".join(["00"] * 15)))
        else:
            dump.append("%04X: %s" % (addr, " ".join(["00"] * 16)))
    with open(os.path.join(dirname, "stack59.txt"), "wb") as f:
        f.write(check.enc_console(("\n".join(dump) + "\n").encode()))

    dmesg = "Wozix 1.0 (maux 65C02)\n[ OK ] Driver nsc: off\n"
    with open(os.path.join(dirname, "guest-dmesg.txt"), "wb") as f:
        f.write(check.enc_console(dmesg.encode()))

    with open(os.path.join(dirname, "summary.txt"), "w") as f:
        f.write("frames=900 why=halt seen\n")
    with open(os.path.join(dirname, "postrun.txt"), "w") as f:
        f.write("fsck.minix rc 0\n")
        f.write("a2minix fsck rc 0\n")
        f.write("block0 identical\n")
    return dirname


def build_tail(dirname):
    """Boot 3's shape: the tail script, the stack dump, the halt."""
    os.makedirs(dirname, exist_ok=True)
    tr = []
    tr.append("[ OK ] Mounted / (minix v2, read-write)\n")
    tr.append("[ OK ] Starting /bin/msh\n")
    tr.append("msh$\n")
    tr.append("TAIL-BEGIN\n")
    tr.append("CHURN-COUNT=10\n")
    for n in (0, 5, 9):
        body = check.enc_console(b"CHUNK-%d\n" % n)
        tr.append("%d %d /tmp/churn/f%d\n" % (check.posix_cksum(body), len(body), n))
    tr.append("CHURN-CKSUM-DONE\n")
    tr.append("CMP-RC=0\n")
    tr.append("CHURN-CREATE-DONE\n")
    tr.append("CHURN-RM-BEGIN\n")
    tr.append("CHURN-RM-RC=0\n")
    tr.append("CHURN-LEFT=0\n")
    tr.append("CHURN-RM-DONE\n")
    tr.append("STACK-RC=0\n")
    tr.append("TELEM-DONE\n")
    tr.append("TAIL-DONE\n")
    tr.append("System halted -- it is safe to reset.\n")
    with open(os.path.join(dirname, "transcript.txt"), "w") as f:
        f.write("".join(tr))
    dump = ["BCD0: %s" % " ".join(["AA"] * 16)]
    for i in range(0, 0x320, 16):
        addr = 0xBCE0 + i
        if addr < 0xBDC0:
            dump.append("%04X: %s" % (addr, " ".join(["00"] * 16)))
        elif addr == 0xBDC0:
            dump.append("%04X: 01 %s" % (addr, " ".join(["00"] * 15)))
        else:
            dump.append("%04X: %s" % (addr, " ".join(["00"] * 16)))
    with open(os.path.join(dirname, "stack59.txt"), "wb") as f:
        f.write(check.enc_console(("\n".join(dump) + "\n").encode()))
    with open(os.path.join(dirname, "summary.txt"), "w") as f:
        f.write("frames=900 why=halt seen boots=1\n")
    with open(os.path.join(dirname, "postrun.txt"), "w") as f:
        f.write("fsck.minix rc 0\n")
        f.write("a2minix fsck rc 0\n")
        f.write("block0 identical\n")
    return dirname


def run_checker(dirname, mode="full"):
    out = subprocess.run([sys.executable, CHECKER, dirname, "--bin-count", str(BIN_COUNT),
                          "--mode", mode], capture_output=True, text=True)
    return out.returncode, out.stdout + out.stderr


def expect_fail(name, mutate, want):
    tmp = tempfile.mkdtemp(prefix="a2940-bad-")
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
    good = tempfile.mkdtemp(prefix="a2940-good-")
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

    good = tempfile.mkdtemp(prefix="a2940-tail-good-")
    try:
        build_tail(good)
        rc, text = run_checker(good, "tail")
        if rc != 0:
            print("FAIL the synthetic tail run did not pass:")
            print(text)
            ok = False
        else:
            print("ok   the synthetic tail run passes (%d checks, 0 failed)"
                  % int(re.search(r"(\d+) checks", text).group(1)))
    finally:
        shutil.rmtree(good, ignore_errors=True)

    def mutate_text(rel, old, new, binary=False):
        def m(d):
            p = os.path.join(d, rel)
            if binary:
                b = open(p, "rb").read()
                o = check.enc_console(old.encode())
                n = check.enc_console(new.encode())
                assert o in b, "mutation target missing in %s" % rel
                open(p, "wb").write(b.replace(o, n, 1))
            else:
                s = open(p).read()
                assert old in s, "mutation target missing in %s: %r" % (rel, old)
                open(p, "w").write(s.replace(old, new, 1))
        return m

    ok &= expect_fail("a missing editor line",
                      mutate_text("transcript.txt", "opts> nodrv=nsc_\n", ""),
                      "editor took")
    ok &= expect_fail("a driver that was not skipped",
                      mutate_text("transcript.txt", "[ OK ] Driver nsc: off\n",
                                  "[ OK ] Driver nsc: no clock found\n"),
                      "boot log shows the skip")
    ok &= expect_fail("a wrong line-edit result",
                      mutate_text("transcript.txt", "CDX92Y3\n", "CDX92Y4\n"),
                      "C1 Up recall")
    ok &= expect_fail("a swallowed Home",
                      mutate_text("transcript.txt", "HM923Z\n", "HM923\n"),
                      "C5 Home")
    ok &= expect_fail("a wrong arithmetic row",
                      mutate_text("transcript.txt", "32767 -32768 15\n", "32767 -32768 16\n"),
                      "C10 div/mod at the 16-bit edges")
    ok &= expect_fail("a wrong /bin count",
                      mutate_text("transcript.txt", "%d\n" % BIN_COUNT, "%d\n" % (BIN_COUNT - 1)),
                      "lsx /bin | wc -l")
    ok &= expect_fail("a wrong nested exit code",
                      mutate_text("transcript.txt", "C3-RC=3\n", "C3-RC=0\n"),
                      "msh -c exit 3")
    ok &= expect_fail("a wrong churn cksum",
                      mutate_text("transcript.txt", " /tmp/churn/f5", " /tmp/churn/f5x"),
                      "churn f5's cksum")
    ok &= expect_fail("a [FAIL] line",
                      mutate_text("transcript.txt", "SOAK-BEGIN\n", "SOAK-BEGIN\n[FAIL] Services\n"),
                      "nothing printed [FAIL]")
    ok &= expect_fail("a missing opt-out in dmesg",
                      mutate_text("guest-dmesg.txt", "[ OK ] Driver nsc: off\n", "", binary=True),
                      "has the skip and no clock read")
    ok &= expect_fail("a clock read anyway",
                      mutate_text("guest-dmesg.txt", "[ OK ] Driver nsc: off\n",
                                  "[ OK ] Driver nsc: off\n[ OK ] Driver nsc: no clock found\n",
                                  binary=True),
                      "no clock")

    def deep_stack(d):
        p = os.path.join(d, "stack59.txt")
        dump = []
        for i in range(0, 0x320, 16):
            addr = 0xBCE0 + i
            if addr == 0xBCE0:
                # a nonzero at the $BCE0 floor: 800 bytes touched (spill > gate)
                dump.append("%04X: 01 %s" % (addr, " ".join(["00"] * 15)))
            else:
                dump.append("%04X: %s" % (addr, " ".join(["00"] * 16)))
        open(p, "wb").write(check.enc_console(("\n".join(dump) + "\n").encode()))
    ok &= expect_fail("a stack over the gate", deep_stack, "soft stack stayed within 800")

    def guard_dirty(d):
        p = os.path.join(d, "stack59.txt")
        dump = []
        for i in range(0, 0x320, 16):
            addr = 0xBCE0 + i
            if addr == 0xBCF0:
                dump.append("%04X: %s AA" % (addr, " ".join(["00"] * 15)))
            else:
                dump.append("%04X: %s" % (addr, " ".join(["00"] * 16)))
        open(p, "wb").write(check.enc_console(("\n".join(dump) + "\n").encode()))
    ok &= expect_fail("a dirty $BCE0-$BCFF guard band", guard_dirty,
                      "soft stack stayed within 800")

    def old_dump(d):
        p = os.path.join(d, "stack59.txt")
        dump = ["%04X: %s" % (0xBCD0 + i, " ".join(["00"] * 16))
                for i in range(0, 0x130, 16)]
        open(p, "wb").write(check.enc_console(("\n".join(dump) + "\n").encode()))
    ok &= expect_fail("an old-format dump starting at $BCD0", old_dump,
                      "stack dump is readable")
    ok &= expect_fail("fsck not clean",
                      mutate_text("postrun.txt", "fsck.minix rc 0", "fsck.minix rc 1"),
                      "fsck.minix -f after the run")
    ok &= expect_fail("a run stopped on a cap",
                      mutate_text("summary.txt", "why=halt seen", "why=wall cap"),
                      "stopped on the halt")

    def tail_fail(name, mutate, want):
        tmp = tempfile.mkdtemp(prefix="a2940-tail-bad-")
        try:
            build_tail(tmp)
            mutate(tmp)
            rc, text = run_checker(tmp, "tail")
            fails = [l for l in text.splitlines() if l.startswith("FAIL")]
            if rc == 0 or not fails:
                print("FAIL %s: the tail checker still passed: %s" % (name, text.strip().splitlines()[-3:]))
                return False
            if want not in "\n".join(fails):
                print("FAIL %s: failed, but not on the intended check: %s" % (name, fails[:3]))
                return False
            print("ok   %s: %s" % (name, fails[0]))
            return True
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    ok &= tail_fail("a tail without the churn",
                    mutate_text("transcript.txt", "CHURN-COUNT=10\n", ""),
                    "ten files were created")
    ok &= tail_fail("a tail with a corrupted stack dump",
                    mutate_text("stack59.txt", "", "", binary=True) if False else
                    (lambda d: open(os.path.join(d, "stack59.txt"), "wb").write(b"")),
                    "stack dump is readable")
    ok &= tail_fail("a tail that did not halt",
                    mutate_text("summary.txt", "why=halt seen", "why=time budget"),
                    "stopped on the halt")
    ok &= tail_fail("an unexpected reboot",
                    mutate_text("summary.txt", "boots=1", "boots=3"),
                    "exactly one boot")
    ok &= tail_fail("a missing rm marker",
                    mutate_text("transcript.txt", "CHURN-RM-DONE\n", ""),
                    "rm -rf phase finished")

    print("test_check_a2940_captures: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Host test for scripts/check-a2939-captures.py (A2-939).

Builds a completely synthetic run directory that satisfies every check, runs
the checker over it, then mutates the evidence one way at a time and requires
the checker to fail on the intended check.  Catches checker bugs at 0 MAME
boots, so a check fix never costs a card boot.

usage: test_check_a2939_captures.py
"""
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKER = os.path.join(HERE, "check-a2939-captures.py")

spec = importlib.util.spec_from_file_location("a2939_check", CHECKER)
check = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = check
spec.loader.exec_module(check)


def build(dirname):
    os.makedirs(dirname, exist_ok=True)
    payload = check.PAYLOAD
    with open(os.path.join(dirname, "dosfile.bin"), "wb") as f:
        f.write(payload)
    with open(os.path.join(dirname, "fixture.do"), "wb") as f:
        f.write(bytes(35 * 16 * 256))
    with open(os.path.join(dirname, "host-listing.txt"), "w") as f:
        f.write(check.FIXTURE_LINE + "\n")
    with open(os.path.join(dirname, "disk2-blocker.txt"), "w") as f:
        f.write("341-0027-a.p5 NOT FOUND (tried in a2diskiing apple2ee apple2e)\n")
        f.write("341-0028-a.rom NOT FOUND (tried in d2fdc apple2ee apple2e)\n")
        f.write("Fatal error: Required files are missing, the machine cannot be run.\n")

    tr = []
    tr.append("a2boot 1.0\n")
    tr.append("booting 1 in 2 s: 1/2 boot, other menu\n")
    tr.append(" 1  /boot/maux (default)\n")
    tr.append(" 2  /boot/maux.old\n")
    tr.append(" 6  Disk II slot 6\n")
    tr.append(" opts: \n")
    tr.append("1/2/6 boot  o options  r reboot\n")
    tr.append("[ OK ] Mounted / (minix v2, read-write)\n")
    tr.append("[ OK ] Console: 80 columns\n")
    tr.append("[ OK ] Starting /bin/msh\n")
    tr.append("msh$ \n")
    tr.append("msh /root/a2939.msh\n")
    tr.append("A2939-BOOT-OK\n")
    tr.append("D01\n")
    tr.append("Wozix apple2e 1.0 1.0 65c02\n")
    tr.append("D02\n")
    tr.append(check.FIXTURE_LINE + "\n")
    tr.append("D03\n")
    tr.append("EXTRACT-RC=0\n")
    tr.append("%d 200 /tmp/dosfile\n" % check.PAYLOAD_CKSUM)
    tr.append("D04\n")
    tr.append("A2939-DOS-DONE\n")
    tr.append("sync\n")
    tr.append("shutdown\n")
    tr.append("System halted -- it is safe to reset.\n")
    with open(os.path.join(dirname, "transcript.txt"), "w") as f:
        f.write("".join(tr))

    with open(os.path.join(dirname, "summary.txt"), "w") as f:
        f.write("frames=650 markers=8 why=all markers seen\n")
    with open(os.path.join(dirname, "postrun.txt"), "w") as f:
        f.write("fsck.minix rc 0\n")
        f.write("a2minix fsck rc 0\n")
        f.write("block0 identical\n")
    return dirname


def run_checker(dirname):
    out = subprocess.run([sys.executable, CHECKER, dirname], capture_output=True, text=True)
    return out.returncode, out.stdout + out.stderr


def expect_fail(name, mutate, want):
    tmp = tempfile.mkdtemp(prefix="a2939-bad-")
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
    good = tempfile.mkdtemp(prefix="a2939-good-")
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

    ok &= expect_fail("a missing D03 marker", mutate_text("transcript.txt", "D03\n", ""), "markers")
    ok &= expect_fail("a menu without the Disk II item",
                      mutate_text("transcript.txt", " 6  Disk II slot 6\n", " 6  slot 6\n"),
                      "Disk II item")
    ok &= expect_fail("a missing [ OK ] Console line",
                      mutate_text("transcript.txt", "[ OK ] Console: 80 columns\n", ""),
                      "mount, 80-column and msh")
    ok &= expect_fail("a [FAIL] line",
                      mutate_text("transcript.txt", "D04\n", "D04\n[FAIL] Services\n"),
                      "nothing printed [FAIL]")
    ok &= expect_fail("a listing that differs from the oracle",
                      mutate_text("transcript.txt", check.FIXTURE_LINE, "04     3 HELLO"),
                      "listing matches the host oracle")
    ok &= expect_fail("a failed extraction",
                      mutate_text("transcript.txt", "EXTRACT-RC=0", "EXTRACT-RC=1"),
                      "dos33cp -x exited 0")
    ok &= expect_fail("a wrong guest cksum",
                      mutate_text("transcript.txt", "%d 200 /tmp/dosfile" % check.PAYLOAD_CKSUM,
                                  "123456 200 /tmp/dosfile"),
                      "guest cksum of the extracted file")

    def corrupt(d):
        p = os.path.join(d, "dosfile.bin")
        b = bytearray(open(p, "rb").read())
        b[10] ^= 0xFF
        open(p, "wb").write(b)
    ok &= expect_fail("a corrupted extraction", corrupt, "extracted file is the payload byte-exact")
    ok &= expect_fail("a short fixture",
                      mutate_text("fixture.do", "", "") if False else
                      (lambda d: open(os.path.join(d, "fixture.do"), "wb").write(bytes(100))),
                      "staged DOS 3.3 fixture")
    ok &= expect_fail("a missing blocker record",
                      mutate_text("disk2-blocker.txt", "341-0028-a.rom NOT FOUND",
                                  "341-0028-a.rom present"),
                      "MAME Disk II blocker")
    ok &= expect_fail("fsck not clean", mutate_text("postrun.txt", "fsck.minix rc 0", "fsck.minix rc 1"),
                      "fsck.minix -f after the run")
    ok &= expect_fail("a run stopped on a cap",
                      mutate_text("summary.txt", "why=all markers seen", "why=wall cap"),
                      "stopped on the halt")

    print("test_check_a2939_captures: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

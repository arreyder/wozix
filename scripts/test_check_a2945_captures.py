#!/usr/bin/env python3
"""Host test for scripts/check-a2945-captures.py (A2-945).

Builds a synthetic run directory that satisfies every check, runs the checker
over it, then mutates the evidence one way at a time and requires the checker
to fail on the intended check.  Catches checker bugs at 0 MAME boots.

usage: test_check_a2945_captures.py
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKER = os.path.join(HERE, "check-a2945-captures.py")
SHA = "ab4f16062f5c4a66962c0efd2ec77d54d6dc9d90d9d157b7afaadd129279d23f"


def build(dirname):
    os.makedirs(dirname, exist_ok=True)
    tr = []
    tr.append("a2boot 1.0\n")
    tr.append("RAM 4096 KiB aux (64 banks), LC ok\n")
    tr.append("memtest ok\n")
    tr.append("loading /boot/maux\n")
    tr.append("[ OK ] CPU 65C02, Apple //e enhanced\n")
    tr.append("[ OK ] Memory 4096 KiB aux in 64 banks, language card\n")
    tr.append("[ OK ] Mounted / (minix v2, read-write)\n")
    tr.append("[ OK ] Console: 80 columns\n")
    tr.append("[ OK ] Serial: slot 2 6551, RTS/CTS in interrupt mode\n")
    tr.append("[ OK ] Driver nsc: no clock found\n")
    tr.append("[ OK ] Starting /bin/msh\n")
    tr.append("msh$ \n")
    tr.append("A2945-RAMWORKS\n")
    tr.append("P01\n")
    tr.append("Wozix apple2e 1.0 1.0 65c02\n")
    tr.append("P02\n")
    tr.append("CPU      65C02 (required by this Wozix build)\n")
    tr.append("ROM      IIe enhanced ($FBB3=06 $FBC0=E0)\n")
    tr.append("banks    63 total, 20 free, 0 lazy (SYS_KSTAT)\n")
    tr.append("slot 1   none\n")
    tr.append("slot 2   Super Serial Card\n")
    tr.append("slot 3   internal 80-column ROM (not scanned)\n")
    tr.append("slot 7   SmartPort\n")
    tr.append("P03\n")
    tr.append("ProcBanks:      3072        384       2112        576       2688  (6/48 banks)\n")
    tr.append("DataPool:        960          0        960          0        960  (0/15 banks)\n")
    tr.append("MainRAM:  64 KiB fixed (kernel flat + ProDOS MLI + video/io)\n")
    tr.append("P04\n")
    tr.append("procs -----------memory(KiB)---------- ------io------ ----system---- ----cpu----\n")
    tr.append(" r  b   free  cache   pool   used    rd   wr  prd  pwr   in    cs    sy us sy id\n")
    tr.append(" 0  0   1280      0    960    896     0    0     0     0     0     0  0  0  0 100\n")
    tr.append("P05\n")
    tr.append("9000: 3E 00 00 00  >...\n")
    tr.append("P06\n")
    tr.append("A000: 03 13 23 33  ....\n")
    tr.append("A000: 05 15 25 35  ....\n")
    tr.append("A000: 06 16 26 36  ....\n")
    tr.append("P07\n")
    tr.append("RAMTEST OK 16 KiB, 1 pass, 7 ticks\n")
    tr.append("P08\n")
    tr.append("pool: 15 banks (712 KiB), 15 free\n")
    tr.append("32 KiB write 9 ticks, read 8 ticks, 32 syscalls\n")
    tr.append("FAIL spawn child (errno 2)\n")
    tr.append("CBANK FAILED 41 checks\n")
    tr.append("P09\n")
    tr.append("[ OK ] Driver nsc: no clock found\n")
    tr.append("P10\n")
    tr.append("/lib/drv/nsc.drv\n")
    tr.append("P11\n")
    tr.append("184\n")
    tr.append("P12\n")
    tr.append("/ 16384 2866 13518 18% /\n")
    tr.append("P13\n")
    tr.append(" PID S BANK PPID COMMAND\n")
    tr.append("   1 A    2    0 [init]\n")
    tr.append("P14\n")
    tr.append("1\n")
    tr.append("P15\n")
    tr.append("A2945-FILE\n")
    tr.append("cat: cannot open /root/a2945.tmp\n")
    tr.append("A2945-DONE\n")
    tr.append("sync\n")
    tr.append("shutdown\n")
    tr.append("System halted -- it is safe to reset.\n")
    with open(os.path.join(dirname, "transcript.txt"), "w") as f:
        f.write("".join(tr))
    with open(os.path.join(dirname, "summary.txt"), "w") as f:
        f.write("frames=1200 why=halt seen boots=1 card-sha %s\n" % SHA)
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
    tmp = tempfile.mkdtemp(prefix="a2945-bad-")
    try:
        build(tmp)
        mutate(tmp)
        rc, text = run_checker(tmp)
        fails = [l for l in text.splitlines() if l.startswith("FAIL")]
        if rc == 0 or not fails:
            print("FAIL %s: the checker still passed: %s"
                  % (name, text.strip().splitlines()[-3:]))
            return False
        if want not in "\n".join(fails):
            print("FAIL %s: failed, but not on the intended check: %s"
                  % (name, fails[:3]))
            return False
        print("ok   %s: %s" % (name, fails[0]))
        return True
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    ok = True
    good = tempfile.mkdtemp(prefix="a2945-good-")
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

    ok &= expect_fail("a missing marker",
                      mutate_text("transcript.txt", "P04\n", ""), "P04")
    ok &= expect_fail("the wrong a2boot bank count",
                      mutate_text("transcript.txt",
                                  "RAM 4096 KiB aux (64 banks), LC ok\n",
                                  "RAM 8192 KiB aux (128 banks), LC ok\n"),
                      "a2boot's census")
    ok &= expect_fail("the wrong direct-boot bank count",
                      mutate_text("transcript.txt",
                                  "[ OK ] Memory 4096 KiB aux in 64 banks, language card\n",
                                  "[ OK ] Memory 8192 KiB aux in 128 banks, language card\n"),
                      "direct boot's census")
    ok &= expect_fail("a wrong lsslot total",
                      mutate_text("transcript.txt", "banks    63 total",
                                  "banks    127 total"),
                      "63 banks total")
    ok &= expect_fail("a wrong ProcBanks total",
                      mutate_text("transcript.txt", "(6/48 banks)",
                                  "(6/47 banks)"),
                      "ProcBanks total is 48")
    ok &= expect_fail("a wrong DataPool total",
                      mutate_text("transcript.txt", "(0/15 banks)",
                                  "(0/79 banks)"),
                      "DataPool total is 15")
    ok &= expect_fail("a wrong vmstat pool",
                      mutate_text("transcript.txt", "   960    896",
                                  "  5056    896"),
                      "pool 960 KiB")
    ok &= expect_fail("a lost probe signature",
                      mutate_text("transcript.txt", "9000: 3E ",
                                  "9000: 3F "),
                      "probe signature")
    ok &= expect_fail("a bank-48 readback mismatch",
                      mutate_text("transcript.txt", "A000: 03 13 23 33 ",
                                  "A000: 03 13 23 34 "),
                      "bank 48 write/read back")
    ok &= expect_fail("a missing ramtest pass",
                      mutate_text("transcript.txt", "RAMTEST OK 16 KiB",
                                  "RAMTEST OK 15 KiB"),
                      "ramtest")
    ok &= expect_fail("a wrong cbank pool size",
                      mutate_text("transcript.txt",
                                  "pool: 15 banks (712 KiB), 15 free",
                                  "pool: 16 banks (760 KiB), 16 free"),
                      "cbank: the 15-bank pool")
    ok &= expect_fail("a wrong cbank KiB base",
                      mutate_text("transcript.txt",
                                  "pool: 15 banks (712 KiB), 15 free",
                                  "pool: 15 banks (960 KiB), 15 free"),
                      "712 KiB")
    ok &= expect_fail("an unexpected cbank failure",
                      mutate_text("transcript.txt", "FAIL spawn child (errno 2)\n",
                                  "FAIL spawn child (errno 2)\nFAIL copies (errno 5)\n"),
                      "beyond the known")
    ok &= expect_fail("a missing cat error",
                      mutate_text("transcript.txt",
                                  "cat: cannot open /root/a2945.tmp\n", ""),
                      "rm removed the file")
    ok &= expect_fail("a reboot",
                      mutate_text("summary.txt", "boots=1", "boots=2"),
                      "exactly one boot")
    ok &= expect_fail("a failed fsck",
                      mutate_text("postrun.txt", "fsck.minix rc 0",
                                  "fsck.minix rc 1"),
                      "fsck.minix")
    ok &= expect_fail("a changed block 0",
                      mutate_text("postrun.txt", "block0 identical",
                                  "block0 CHANGED"),
                      "block 0")

    print("test_check_a2945_captures: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

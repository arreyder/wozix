#!/usr/bin/env python3
"""A2-942: judge the one-boot promotion smoke of the promoted workstation card.

Inputs (written by scripts/test-a2942-mame.sh): transcript.txt, summary.txt
(carries `boots=N`, the rising-edge boot-banner count), postrun.txt, and the
pinned card sha.  Anchored whole lines in order; the boot count must be 1.

usage: check-a2942-captures.py RUNDIR [--expect-sha SHA]
"""
import argparse
import os
import re
import sys


def read(path):
    try:
        with open(path, "r", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


class Score:
    def __init__(self):
        self.passed = 0
        self.failed = 0

    def check(self, cond, name, detail=""):
        if cond:
            self.passed += 1
            print("ok   %s%s" % (name, ("  [%s]" % detail) if detail else ""))
        else:
            self.failed += 1
            print("FAIL %s%s" % (name, ("  [%s]" % detail) if detail else ""))
        return bool(cond)

    def note(self, name, detail=""):
        print("note %s%s" % (name, ("  [%s]" % detail) if detail else ""))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rundir")
    ap.add_argument("--expect-sha", default="")
    a = ap.parse_args()
    rd = a.rundir
    tr = read(os.path.join(rd, "transcript.txt"))
    lines = tr.splitlines()
    sc = Score()

    def seq(pattern, name, start):
        for i in range(start + 1, len(lines)):
            if re.search(pattern, lines[i]):
                sc.check(True, name, "line %d" % i)
                return i
        sc.check(False, name, "not found")
        return start

    # ------------------------------------------------------------- boot
    last = -1
    last = seq(r"^\[ OK \] Mounted / \(minix v2, read-write\)$", "the mount line", last)
    i80 = seq(r"^\[ OK \] Console: 80 columns$", "80-column boot", last)
    last = seq(r"^\[ OK \] Starting /bin/msh$", "boot reaches msh", i80)
    imsh = last
    last = seq(r"^(?:msh|a2e0)\$ ?$", "the live prompt", last)
    # the driver line must be in the boot section, before the prompt (the
    # guest's own `dmesg | grep Driver` prints the same text later)
    window = [l for l in lines[i80:imsh] if "Driver nsc" in l]
    sc.check(bool(window), "/lib/drv/nsc.drv loaded in the boot log (no DS1216E in MAME)",
             window[:1])

    # ------------------------------------------------------------- smoke
    last = seq(r"^PROMO-BOOT-OK$", "the smoke script began", last)
    last = seq(r"^P01$", "P01", last)
    last = seq(r"^Wozix apple2e 1\.0 1\.0 65c02$", "uname -a", last)
    last = seq(r"^P02$", "P02", last)
    cpu = seq(r"^CPU      65C02\b.*$", "lsslot: CPU", last)
    rom = seq(r"^ROM      IIe enhanced \(\$FBB3=06 \$FBC0=E0\)$", "lsslot: ROM", last)
    banks = seq(r"^banks    \d+ total, \d+ free, \d+ lazy \(SYS_KSTAT\)$", "lsslot: banks", last)
    slot2 = seq(r"^slot 2   Super Serial Card$", "lsslot: slot 2 SSC", last)
    slot7 = seq(r"^slot 7   SmartPort$", "lsslot: slot 7 SmartPort", last)
    sc.check(not any("Uthernet" in l or "W5100" in l for l in lines),
             "lsslot found no false-positive Uthernet in MAME")
    last = max(cpu, rom, banks, slot2, slot7)
    last = seq(r"^P03$", "P03", last)
    last = seq(r"^\[ OK \] Driver nsc: no clock found$",
               "the guest's `dmesg | grep Driver` shows the driver", last)
    last = seq(r"^P04$", "P04", last)
    last = seq(r"^ProcBanks: +\d+[KMG]? +\d+[KMG]? +\d+[KMG]? +\d+[KMG]? +\d+[KMG]? +\(\d+/\d+ banks\)$",
               "free: ProcBanks pool", last)
    last = seq(r"^P05$", "P05", last)
    last = seq(r"^/ \d+ \d+ \d+ \d+% /$", "df /: the block values line", last)
    last = seq(r"^P06$", "P06", last)
    last = seq(r"^184$", "lsx -l /bin | wc -l = 184", last)
    last = seq(r"^PROMO-DONE$", "the smoke script ended", last)
    last = seq(r"^System halted -- it is safe to reset\.$", "the clean halt", last)

    fails = [l for l in lines if l.startswith("[FAIL]")]
    sc.check(not fails, "nothing printed [FAIL]", "; ".join(fails[:3]))
    sc.check(not any(l.strip() == "msh: oom" for l in lines), "msh never ran out of heap")

    # ------------------------------------------------------------- closure
    summary = read(os.path.join(rd, "summary.txt")).strip()
    sc.check("why=halt seen" in summary, "the run stopped on the halt", summary)
    mb = re.search(r"boots=(\d+)", summary)
    sc.check(mb is not None and int(mb.group(1)) == 1,
             "exactly one boot: no unexpected reboot", summary)
    post = read(os.path.join(rd, "postrun.txt"))
    sc.check("fsck.minix rc 0" in post, "fsck.minix -f after the run",
             [l for l in post.splitlines() if "fsck" in l][:2])
    sc.check("a2minix fsck rc 0" in post, "a2minix fsck after the run")
    sc.check("block0 identical" in post, "block 0 unchanged against the pin")
    if a.expect_sha:
        sc.check(re.search(r"card-sha %s$" % re.escape(a.expect_sha),
                           read(os.path.join(rd, "summary.txt")), re.M) is not None,
                 "the booted card is the pinned sha", a.expect_sha[:16])

    print("check-a2942: %d checks, %d failed" % (sc.passed + sc.failed, sc.failed))
    print("check-a2942: %s" % ("PASS" if sc.failed == 0 else "FAIL"))
    return 0 if sc.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())

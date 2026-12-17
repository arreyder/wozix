#!/usr/bin/env python3
"""A2-945: judge the one-boot 4 MB (64-bank) RamWorks qualification of the
promoted workstation card.

Inputs (written by scripts/test-a2945-mame.sh): transcript.txt, summary.txt
(carries `boots=N`, the rising-edge boot-banner count), postrun.txt, and the
pinned card sha.  Anchored whole lines in order; the boot count must be 1.

The 64-bank expectation is derived from source, not from the run: a2boot's
count_banks() and the direct boot's census both count distinct physical banks
(64 under the mask); the kernel's SYS_KSTAT banks_total is
2 + PRC_FREE_CNT + POOL_N = 2 + 46 + 15 = 63 (bank 59 is the VFS's, the free
list caps at PBP_FLCAP=46); the data pool is the remaining 15 banks (960 KiB).
cbank's own `pool: 15 banks (960 KiB), 15 free` line is the tool's independent
check of the same number.  The card's /bin/cbank is the llvm-mos build, which
spawns /bin/lcbank for its child check; the promoted card does not ship that
name, so a `FAIL spawn child` is the known card-packaging gap and is noted,
while any other cbank FAIL line fails the run.

usage: check-a2945-captures.py RUNDIR [--expect-sha SHA]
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
    last = seq(r"^a2boot 1\.0$", "the a2boot banner", last)
    last = seq(r"^RAM 4096 KiB aux \(64 banks\), LC ok$",
               "a2boot's census: 4096 KiB in 64 banks", last)
    last = seq(r"^memtest ok$", "a2boot's memtest passed", last)
    last = seq(r"^\[ OK \] CPU 65C02, Apple //e enhanced$",
               "the direct boot began", last)
    last = seq(r"^\[ OK \] Memory 4096 KiB aux in 64 banks, language card$",
               "the direct boot's census: 4096 KiB in 64 banks", last)
    last = seq(r"^\[ OK \] Mounted / \(minix v2, read-write\)$",
               "the mount line", last)
    i80 = seq(r"^\[ OK \] Console: 80 columns$", "80-column boot", last)
    last = seq(r"^\[ OK \] Starting /bin/msh$", "boot reaches msh", i80)
    imsh = last
    last = seq(r"^msh\$ ?$", "the live prompt", last)
    # the boot driver line must be in the direct boot's log, before the prompt
    # (the guest's own `dmesg | grep Driver` prints the same text later)
    window = [l for l in lines[i80:imsh] if "Driver nsc" in l]
    sc.check(bool(window), "/lib/drv/nsc.drv loaded in the boot log",
             window[:1])

    # ------------------------------------------------------------- the script
    last = seq(r"^A2945-RAMWORKS$", "the qualification script began", last)
    last = seq(r"^P01$", "P01", last)
    last = seq(r"^Wozix apple2e 1\.0 1\.0 65c02$", "uname -a", last)
    last = seq(r"^P02$", "P02", last)
    cpu = seq(r"^CPU      65C02\b.*$", "lsslot: CPU", last)
    rom = seq(r"^ROM      IIe enhanced \(\$FBB3=06 \$FBC0=E0\)$",
              "lsslot: ROM", last)
    banks = seq(r"^banks    63 total, \d+ free, \d+ lazy \(SYS_KSTAT\)$",
                "lsslot: 63 banks total (64 minus the VFS bank)", last)
    slot2 = seq(r"^slot 2   Super Serial Card$", "lsslot: slot 2 SSC", last)
    slot7 = seq(r"^slot 7   SmartPort$", "lsslot: slot 7 SmartPort", last)
    sc.check(not any("Uthernet" in l or "W5100" in l for l in lines),
             "lsslot found no false-positive Uthernet in MAME")
    last = max(cpu, rom, banks, slot2, slot7)

    last = seq(r"^P03$", "P03", last)
    proc = None
    for i in range(last + 1, len(lines)):
        m = re.search(
            r"^ProcBanks: +(\d+[KMG]?) +(\d+[KMG]?) +(\d+[KMG]?) "
            r"+(\d+[KMG]?) +(\d+[KMG]?) +\((\d+)/(\d+) banks\)$", lines[i])
        if m:
            proc = (i, m)
            break
    if proc:
        i, m = proc
        tot = int(re.match(r"\d+", m.group(1)).group(0))
        sc.check(m.group(7) == "48", "free: ProcBanks total is 48 banks",
                 "line %d" % i)
        sc.check(tot == 48 * 64, "free: ProcBanks total is 3072 KiB",
                 m.group(1))
        last = i
    else:
        sc.check(False, "free: ProcBanks line", "not found")
    pool = None
    for i in range(last + 1, len(lines)):
        m = re.search(
            r"^DataPool: +(\d+[KMG]?) +(\d+[KMG]?) +(\d+[KMG]?) "
            r"+(\d+[KMG]?) +(\d+[KMG]?) +\((\d+)/(\d+) banks\)$", lines[i])
        if m:
            pool = (i, m)
            break
    if pool:
        i, m = pool
        tot = int(re.match(r"\d+", m.group(1)).group(0))
        sc.check(m.group(7) == "15", "free: DataPool total is 15 banks",
                 "line %d" % i)
        sc.check(tot == 15 * 64, "free: DataPool total is 960 KiB",
                 m.group(1))
        last = i
    else:
        sc.check(False, "free: DataPool line", "not found")
    last = seq(r"^MainRAM:.*$", "free: MainRAM line", last)

    last = seq(r"^P04$", "P04", last)
    vh = seq(r"^procs -----------memory\(KiB\)---------- ------io------ "
             r"----system---- ----cpu----$", "vmstat header", last)
    vh2 = seq(r"^ r  b   free  cache   pool   used    rd   wr  prd  pwr   "
              r"in    cs    sy us sy id$", "vmstat column header", vh)
    vrow = None
    for i in range(vh2 + 1, min(vh2 + 40, len(lines))):
        f = lines[i].split()
        if len(f) == 16 and f[4] == "960":
            vrow = i
            break
    sc.check(vrow is not None, "vmstat: a row with pool 960 KiB (15 banks)",
             "line %s" % vrow)
    last = vrow if vrow is not None else vh2

    last = seq(r"^P05$", "P05", last)
    last = seq(r"^9000: 3E ", "bank 62 keeps its probe signature at $9000",
               last)
    last = seq(r"^P06$", "P06", last)
    last = seq(r"^A000: 03 13 23 33 ", "bank 48 write/read back", last)
    last = seq(r"^A000: 05 15 25 35 ", "bank 55 write/read back", last)
    last = seq(r"^A000: 06 16 26 36 ", "bank 62 write/read back", last)
    last = seq(r"^P07$", "P07", last)
    last = seq(r"^RAMTEST OK 16 KiB, 1 pass, \d+ ticks$",
               "ramtest: a 16 KiB userland buffer, one pass", last)

    last = seq(r"^P08$", "P08", last)
    # cbank's KiB base is its bank window, 190 pages x 256 B = 48640 B
    # (BM_BANK_BYTES), not the 64 KiB of a full bank: 15 x 48640 / 1024 = 712.
    cbp = None
    for i in range(last + 1, len(lines)):
        m = re.search(r"^pool: (\d+) banks \((\d+) KiB\), (\d+) free$", lines[i])
        if m:
            cbp = (i, m)
            break
    if cbp:
        i, m = cbp
        sc.check(m.group(1) == "15" and m.group(3) == "15",
                 "cbank: the 15-bank pool", "line %d" % i)
        sc.check(int(m.group(2)) == 15 * 48640 // 1024,
                 "cbank: 712 KiB (15 x 190 pages x 256 B)", m.group(2))
        last = i
    else:
        sc.check(False, "cbank: the pool line", "not found")
    last = seq(r"^32 KiB write \d+ ticks, read \d+ ticks, \d+ syscalls$",
               "cbank: pool read/write across banks", last)
    # cbank's child check spawns /bin/lcbank, which the promoted card does not
    # ship (its /bin/cbank is the llvm-mos build).  A pass is the clean
    # outcome; the known spawn-child failure is tolerated and noted; any other
    # FAIL line fails the run.
    cbfails = []
    cbend = None
    for i in range(last + 1, len(lines)):
        if re.match(r"^CBANK (OK|FAILED) \d+ checks$", lines[i]):
            cbend = lines[i]
            break
        m = re.match(r"^FAIL (.+)$", lines[i])
        if m and m.group(1) not in cbfails:
            cbfails.append(m.group(1))
    known = [f for f in cbfails if f.startswith("spawn child (errno ")]
    other = [f for f in cbfails if f not in known]
    sc.check(cbend is not None, "cbank: the tool reached its verdict", cbend)
    sc.check(not other, "cbank: no failure beyond the known /bin/lcbank child spawn",
             "; ".join(other[:3]))
    if cbend and cbend.startswith("CBANK OK"):
        sc.note("cbank: full pass", cbend)
    elif cbend:
        sc.note("cbank: known /bin/lcbank child-spawn gap", cbend)

    last = seq(r"^P09$", "P09", last)
    last = seq(r"^\[ OK \] Driver nsc: no clock found$",
               "the guest's `dmesg | grep Driver` shows the driver", last)
    last = seq(r"^P10$", "P10", last)
    last = seq(r"^/lib/drv/nsc\.drv$", "ls /lib/drv/nsc.drv", last)
    last = seq(r"^P11$", "P11", last)
    last = seq(r"^184$", "ls /bin | wc -l = 184", last)
    last = seq(r"^P12$", "P12", last)
    last = seq(r"^/ \d+ \d+ \d+ \d+% /$", "df /: the block values line", last)
    last = seq(r"^P13$", "P13", last)
    last = seq(r"^ PID S BANK PPID COMMAND$", "ps: the process table header",
               last)
    last = seq(r"^P14$", "P14", last)
    last = seq(r"^1$", "uname -a | wc -l = 1 (a pipeline)", last)
    last = seq(r"^P15$", "P15", last)
    last = seq(r"^A2945-FILE$", "the file was written and read back", last)
    last = seq(r"^cat: cannot open /root/a2945\.tmp$", "rm removed the file",
               last)
    last = seq(r"^A2945-DONE$", "the script ended", last)
    last = seq(r"^System halted -- it is safe to reset\.$", "the clean halt",
               last)

    fails = [l for l in lines if l.startswith("[FAIL]")]
    sc.check(not fails, "nothing printed [FAIL]", "; ".join(fails[:3]))
    sc.check(not any(l.strip() == "msh: oom" for l in lines),
             "msh never ran out of heap")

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

    print("check-a2945: %d checks, %d failed" % (sc.passed + sc.failed, sc.failed))
    print("check-a2945: %s" % ("PASS" if sc.failed == 0 else "FAIL"))
    return 0 if sc.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())

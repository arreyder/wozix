#!/usr/bin/env python3
"""A2-940 boot 1: judge the nodrv=nsc opt-out, the msh line editor and the
bounded soak from the retained run.

Every step is anchored: the expected line must appear after the previous
step's, so a screen-scrape capture is a window and one line cannot answer for
two ordered steps (the A2-906 lesson).  The churn cksums are checked against
the host oracle of the *encoded* text the shell writes (bit 7 + CR, A2-925),
and the bank-59 stack dump is decoded and measured.

usage: check-a2940-captures.py RUNDIR --bin-count N
"""
import argparse
import os
import re
import sys


def read(path, binary=False):
    try:
        if binary:
            with open(path, "rb") as f:
                return f.read()
        with open(path, "r", errors="replace") as f:
            return f.read()
    except OSError:
        return b"" if binary else ""


def dec_console(data):
    """Inverse of the guest's maux text: strip bit 7 first, then CR -> LF."""
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


def enc_console(data):
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in data)


def posix_cksum(data):
    table = []
    for i in range(256):
        c = i << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if c & 0x80000000 else (c << 1) & 0xFFFFFFFF
        table.append(c)
    crc = 0
    for b in data:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ table[((crc >> 24) ^ b) & 0xFF]
    n = len(data)
    while n:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ table[((crc >> 24) ^ (n & 0xFF)) & 0xFF]
        n >>= 8
    return crc ^ 0xFFFFFFFF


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


def tail_checks(sc, tr, last, rd):
    """The soak's tail (boot 3): the churn, the stack dump and the telemetry."""
    def find_after(pattern, start):
        lines = tr.splitlines()
        for i in range(start + 1, len(lines)):
            if re.search(pattern, lines[i]):
                return i
        return None

    def seq(pattern, name, start):
        i = find_after(pattern, start)
        sc.check(i is not None, name, "line %s" % i if i is not None else "not found")
        return i if i is not None else start

    last = seq(r"^TAIL-BEGIN$", "the tail began", last)
    last = seq(r"^CHURN-COUNT=10$", "ten files were created", last)
    host = {n: posix_cksum(enc_console(b"CHUNK-%d\n" % n)) for n in (0, 5, 9)}
    for n in (0, 5, 9):
        m = None
        i = last
        lines = tr.splitlines()
        for j in range(last + 1, len(lines)):
            mm = re.match(r"^(\d+) (\d+) /tmp/churn/f%d$" % n, lines[j])
            if mm:
                m, i = mm, j
                break
        sc.check(m is not None and int(m.group(1)) == host[n] and int(m.group(2)) == 8,
                 "churn f%d's cksum matches the host oracle (console-encoded)" % n,
                 "guest %s host %d" % ((m.group(1), m.group(2)) if m else "missing", host[n]))
        if i is not None:
            last = i
    last = seq(r"^CHURN-CKSUM-DONE$", "the churn cksums were printed", last)
    last = seq(r"^CMP-RC=0$", "the renamed copy compares equal", last)
    last = seq(r"^CHURN-CREATE-DONE$", "the create/cksum/cmp phase finished", last)
    last = seq(r"^CHURN-RM-BEGIN$", "the rm -rf phase began", last)
    last = seq(r"^CHURN-RM-RC=0$", "rm -rf returned 0", last)
    last = seq(r"^CHURN-LEFT=0$", "rm -rf left /tmp empty", last)
    last = seq(r"^CHURN-RM-DONE$", "the rm -rf phase finished", last)
    last = seq(r"^STACK-RC=0$", "the bank-59 stack dump returned 0", last)
    last = seq(r"^TELEM-DONE$", "the telemetry ran", last)
    last = seq(r"^TAIL-DONE$", "the tail ended", last)
    last = seq(r"^System halted -- it is safe to reset\.$", "the clean halt", last)

    raw = read(os.path.join(rd, "stack59.txt"), binary=True)
    dec = dec_console(raw).decode("latin-1")
    depth = 0
    found = False
    rows = re.findall(r"^([0-9A-F]{4}):\s*((?:[0-9A-F]{2} )*[0-9A-F]{2})", dec, re.M)
    for addr, hexes in rows:
        for k, h in enumerate(hexes.split()):
            if int(h, 16):
                depth = 0xC000 - (int(addr, 16) + k)
                found = True
                break
        if found:
            break
    if not rows:
        sc.check(False, "the bank-59 stack dump is readable", repr(dec[:80]))
    else:
        sc.check(depth <= 800, "the bank-59 soft stack stayed within 800 bytes",
                 "%d of 1024 touched (all zeros in the window: depth 0)" % depth)
        sc.note("stack depth", "%d bytes (the A2-906 gate is 800)" % depth)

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
    print("check-a2940: %d checks, %d failed" % (sc.passed + sc.failed, sc.failed))
    print("check-a2940: %s" % ("PASS" if sc.failed == 0 else "FAIL"))
    return 0 if sc.failed == 0 else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rundir")
    ap.add_argument("--bin-count", type=int, default=184)
    ap.add_argument("--mode", choices=("full", "tail"), default="full")
    a = ap.parse_args()
    rd = a.rundir
    tr = read(os.path.join(rd, "transcript.txt"))
    sc = Score()

    def find_after(pattern, start, text=None):
        t = tr if text is None else text
        lines = t.splitlines()
        for i in range(start + 1, len(lines)):
            if re.search(pattern, lines[i]):
                return i
        return None

    def seq(pattern, name, start):
        i = find_after(pattern, start)
        sc.check(i is not None, name, "line %s" % i if i is not None else "not found")
        return i if i is not None else start

    # ------------------------------------------------------- boot + opt-out
    # the order on the glass: countdown -> menu editor -> the boot lines ->
    # the driver log line (bootmsg puts it on the console) -> the prompt.
    # The tail mode (boot 3) has no menu: the countdown auto-boots maux.
    last = -1
    if a.mode == "full":
        last = seq(r"^booting 1 in \d s: 1/2 boot, other menu$", "the a2boot countdown", last)
        last = seq(r"^opts> nodrv=nsc_?$", "the menu's o editor took `nodrv=nsc`", last)
    last = seq(r"^\[ OK \] Mounted / \(minix v2, read-write\)$", "the mount line", last)
    if a.mode == "full":
        last = seq(r"^\[ OK \] Driver nsc: off$",
                   "the boot log shows the skip: [ OK ] Driver nsc: off", last)
    last = seq(r"^\[ OK \] Starting /bin/msh$", "boot reaches msh", last)
    last = seq(r"^msh\$ ?$", "the live prompt", last)
    if a.mode == "full":
        sc.check(find_after(r"no clock found", 0) is None,
                 "no `no clock found` line: the driver really was not opened")
    fails = [l for l in tr.splitlines() if l.startswith("[FAIL]")]
    sc.check(not fails, "nothing printed [FAIL]", "; ".join(fails[:3]))
    sc.check(find_after(r"^msh: oom$", 0) is None, "msh never ran out of heap")

    if a.mode == "tail":
        return tail_checks(sc, tr, last, rd)

    # ------------------------------------------------------- the line editor
    last = seq(r"^CDX92Y3$", "C1 Up recall + Left/Right + mid-line insert runs CDX92Y3", last)
    last = seq(r"^CDX2Y$", "C2 $0B up, DELETE and OPTION+H run CDX2Y", last)
    last = seq(r"^CT923Y$", "C3 ^A/^E run CT923Y", last)
    last = seq(r"^AFTERU$", "C4 OPTION+U killed the line; the next line runs", last)
    last = seq(r"^HM923Z$", "C5 Home ESC[H / End ESC[F run HM923Z", last)
    last = seq(r"^SS923W$", "C6 Home ESC[1~ / End ESC[4~ run SS923W", last)
    last = seq(r"^SSO923W$", "C7 Home ESC O H / End ESC O F run SSO923W", last)
    last = seq(r"^DL923$", "C8 forward Delete ESC[3~ runs DL923", last)
    last = seq(r"^SW923$", "C9 the unknown CSI/SS3 left the line alone", last)
    for pat, name in ((r"^3 1 -3 -1$", "C10 div/mod, both signs"),
                      (r"^123 45$", "C10 div/mod, 16-bit operands"),
                      (r"^32767 -32768 15$", "C10 div/mod at the 16-bit edges"),
                      (r"^RC=0$", "C10 $? is 0 after them")):
        last = seq(pat, name, last)
    last = seq(r"^ PID S BANK PPID COMMAND$", "C11 ps header", last)
    last = seq(r"^ProcBanks:", "C11 free", last)
    last = seq(r"^Filesystem 1K-blocks Used Available Use% Mounted-on$", "C11 df header", last)
    last = seq(r"^/ +16384 ", "C11 df row for / (16 MiB card)", last)
    last = seq(r"^%d$" % a.bin_count, "C11 lsx /bin | wc -l = %d" % a.bin_count, last)
    last = seq(r"^DRV-LINE=\[ OK \] Driver nsc: off$",
               "the guest's own `dmesg | grep Driver` shows the skip", last)

    # ------------------------------------------------------- the soak
    last = seq(r"^SOAK-BEGIN$", "the soak's phase A began", last)
    last = seq(r"^BASE-PB=.*ProcBanks:", "phase A's baseline free", last)
    last = seq(r"^BASE-PS=\d+$", "phase A's baseline ps", last)
    # the nested scripts print their own markers before the driver's RCs
    last = seq(r"^NEST-LEVEL-3-DONE$", "nested level 3 finished", last)
    last = seq(r"^N1-RC=0$", "the three nested msh levels returned 0", last)
    last = seq(r"^C3-RC=3$", "a nested `msh -c exit 3` returned 3", last)
    last = seq(r"^CMD-RC=0$", "a nested `msh -c echo` returned 0", last)
    last = seq(r"^NEST-VAR=soakenv$", "an exported variable reached the nested shell", last)
    last = seq(r"^NEST-DONE$", "the nested phase finished", last)
    last = seq(r"^CHURN-BEGIN$", "the churn began", last)
    last = seq(r"^CHURN-COUNT=10$", "ten files were created", last)
    host = {n: posix_cksum(enc_console(b"CHUNK-%d\n" % n)) for n in (0, 5, 9)}
    for n in (0, 5, 9):
        m = None
        i = last
        lines = tr.splitlines()
        for j in range(last + 1, len(lines)):
            mm = re.match(r"^(\d+) (\d+) /tmp/churn/f%d$" % n, lines[j])
            if mm:
                m, i = mm, j
                break
        sc.check(m is not None and int(m.group(1)) == host[n] and int(m.group(2)) == 8,
                 "churn f%d's cksum matches the host oracle (console-encoded)" % n,
                 "guest %s host %d" % ((m.group(1), m.group(2)) if m else "missing", host[n]))
        if i is not None:
            last = i
    last = seq(r"^CHURN-CKSUM-DONE$", "the churn cksums were printed", last)
    last = seq(r"^CMP-RC=0$", "the renamed copy compares equal", last)
    last = seq(r"^CHURN-LEFT=0$", "rm -rf left /tmp empty", last)
    last = seq(r"^CHURN-DONE$", "the churn finished", last)
    last = seq(r"^STACK-RC=0$", "the bank-59 stack dump returned 0", last)
    last = seq(r"^TELEM-DONE$", "the telemetry ran", last)
    last = seq(r"^SOAK-END$", "the soak ended", last)
    last = seq(r"^System halted -- it is safe to reset\.$", "the clean halt", last)

    # ------------------------------------------------------- the stack dump
    raw = read(os.path.join(rd, "stack59.txt"), binary=True)
    dec = dec_console(raw).decode("latin-1")
    depth = None
    m = re.search(r"^BCD0:\s*(.*)$", dec, re.M)
    if m:
        # mem's dump lines are `ADDR: xx xx ...`; find the first nonzero byte
        rows = re.findall(r"^([0-9A-F]{4}):\s*((?:[0-9A-F]{2} )*[0-9A-F]{2})", dec, re.M)
        for addr, hexes in rows:
            for k, h in enumerate(hexes.split()):
                if int(h, 16):
                    depth = 0xC000 - (int(addr, 16) + k)
                    break
            if depth is not None:
                break
    if depth is None:
        sc.check(False, "the bank-59 stack dump is readable", repr(dec[:80]))
    else:
        sc.check(depth <= 800,
                 "the bank-59 soft stack stayed within 800 bytes",
                 "%d of 1024 touched, first nonzero at $%04X" % (depth, 0xC000 - depth))
        sc.note("stack depth", "%d bytes (the A2-906 gate is 800)" % depth)

    # ------------------------------------------------------- closure
    summary = read(os.path.join(rd, "summary.txt")).strip()
    sc.check("why=halt seen" in summary, "the run stopped on the halt", summary)
    post = read(os.path.join(rd, "postrun.txt"))
    sc.check("fsck.minix rc 0" in post, "fsck.minix -f after the run",
             [l for l in post.splitlines() if "fsck" in l][:2])
    sc.check("a2minix fsck rc 0" in post, "a2minix fsck after the run")
    sc.check("block0 identical" in post, "block 0 unchanged against the pin")
    dmesg = dec_console(read(os.path.join(rd, "guest-dmesg.txt"), binary=True)).decode("latin-1")
    sc.check(re.search(r"^\[ OK \] Driver nsc: off$", dmesg, re.M) is not None
             and re.search(r"Driver nsc: no clock", dmesg, re.M) is None,
             "/var/log/dmesg has the skip and no clock read",
             [l for l in dmesg.splitlines() if "Driver" in l][:2])

    print("check-a2940: %d checks, %d failed" % (sc.passed + sc.failed, sc.failed))
    print("check-a2940: %s" % ("PASS" if sc.failed == 0 else "FAIL"))
    return 0 if sc.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())

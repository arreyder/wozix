#!/usr/bin/env python3
"""A2-939: judge the one-boot MAME run of the unified card for the Disk II /
DOS 3.3 work (a2-928 + a2-932 merged).

What this run can and cannot cover: MAME's apple2ee Disk II NG controller
needs two PROMs the lab does not have (341-0027-a.p5 and the d2fdc's
341-0028-a.rom: "Required files are missing, the machine cannot be run"), so
the floppy bootstrap and the chainload are qualified in the CPU harness
(scripts/test-a2boot-floppy.sh, check-a2boot-disk2.py, test-a2boot.sh) and in
the stage evidence; this boot covers what MAME can: the a2boot countdown and
menu (with its `6  Disk II slot 6` item), the Minix boot, the DOS 3.3 reader
in-guest against the host oracle, and the clean shutdown.

usage: check-a2939-captures.py RUNDIR
"""
import json
import os
import re
import sys

PAYLOAD = bytes(range(200))          # the fixture's HELLO binary payload
FIXTURE_LINE = "04     2 HELLO"      # the host dos33cp -l oracle line


def posix_cksum(data):
    """The guest cksum(1) value: CRC-32 (poly 0x04C11DB7) then the length."""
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


PAYLOAD_CKSUM = posix_cksum(PAYLOAD)


def read(path, binary=False):
    try:
        if binary:
            with open(path, "rb") as f:
                return f.read()
        with open(path, "r", errors="replace") as f:
            return f.read()
    except OSError:
        return b"" if binary else ""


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
    if len(sys.argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    rd = sys.argv[1]
    tr = read(os.path.join(rd, "transcript.txt"))
    sc = Score()

    def first(pattern, text=None):
        m = re.search(pattern, tr if text is None else text, re.M)
        if not m:
            return None
        return (tr if text is None else text)[:m.start()].count("\n")

    def all_lines(pattern, text=None):
        out, last = [], None
        for m in re.finditer(pattern, tr if text is None else text, re.M):
            if m.group(0) != last:
                out.append(m.group(0))
                last = m.group(0)
        return out

    # ------------------------------------------------------------- 1. markers
    marks = ["boot-prompt", "boot-ok", "d01", "d02", "d03", "d04", "dos-done", "halted"]
    res = {"boot-prompt": r"^(?:msh|a2e0)\$ ", "boot-ok": r"^A2939-BOOT-OK$",
           "dos-done": r"^A2939-DOS-DONE$",
           "halted": r"^System halted -- it is safe to reset\.$"}
    for n in marks:
        res.setdefault(n, "^%s$" % n.upper())
    idx = {n: first(res[n]) for n in marks}
    missing = [n for n in marks if idx[n] is None]
    if missing:
        sc.check(False, "all %d markers present" % len(marks), "missing %s" % missing)
    else:
        order = [idx[n] for n in marks]
        sc.check(order == sorted(order) and len(set(order)) == len(order),
                 "all %d markers in order" % len(marks),
                 "prompt at capture %d, halt at %d" % (idx["boot-prompt"], idx["halted"]))

    # ------------------------------------------------------------- 2. a2boot
    cd = first(r"^booting 1 in \d s: 1/2 boot, other menu$")
    sc.check(cd is not None, "a2boot's countdown was on the glass")
    menu = [r"^\s*1  /boot/maux \(default\)$", r"^\s*2  /boot/maux\.old$",
            r"^\s*6  Disk II slot 6$", r"^1/2/6 boot  o options  r reboot$"]
    got = [first(p) for p in menu]
    sc.check(all(v is not None for v in got),
             "the menu shows both kernels and the Slot 6 Disk II item",
             "%d/%d lines" % (sum(1 for v in got if v is not None), len(menu)))
    sc.check(first(r"^\[ OK \] Mounted / \(minix v2, read-write\)$") is not None
             and first(r"^\[ OK \] Console: 80 columns$") is not None
             and first(r"^\[ OK \] Starting /bin/msh$") is not None,
             "the kernel's mount, 80-column and msh lines")
    fails = all_lines(r"^\[FAIL\].*$")
    sc.check(not fails, "nothing printed [FAIL]", "; ".join(fails[:3]))
    sc.check(not all_lines(r"^msh: oom$"), "msh never ran out of heap")

    # ------------------------------------------------------------- 3. dos33cp
    uname = all_lines(r"^Wozix apple2e 1\.0 1\.0 65c02$")
    sc.check(bool(uname), "uname -a: Wozix apple2e 1.0 1.0 65c02", uname[:1])
    host = read(os.path.join(rd, "host-listing.txt")).strip()
    sc.check(host == FIXTURE_LINE, "the host dos33cp -l oracle line", repr(host))
    listing = [l for l in all_lines(r"^04\s+2 HELLO$") ]
    sc.check(listing and listing[0] == FIXTURE_LINE,
             "the guest dos33cp -l listing matches the host oracle", listing[:1])
    sc.check(first(r"^EXTRACT-RC=0$") is not None, "dos33cp -x exited 0")
    m = re.search(r"^(\d+) (\d+) /tmp/dosfile$", tr, re.M)
    sc.check(m is not None and int(m.group(1)) == PAYLOAD_CKSUM and int(m.group(2)) == len(PAYLOAD),
             "the guest cksum of the extracted file matches the host oracle",
             "guest %s host %d" % ((m.group(1), m.group(2)) if m else "missing", PAYLOAD_CKSUM))
    raw = read(os.path.join(rd, "dosfile.bin"), binary=True)
    sc.check(raw == PAYLOAD, "the extracted file is the payload byte-exact",
             "%d B vs %d" % (len(raw), len(PAYLOAD)))
    fixture = read(os.path.join(rd, "fixture.do"), binary=True)
    sc.check(len(fixture) == 143360, "the staged DOS 3.3 fixture is 140 KB",
             "%d B" % len(fixture))

    # ------------------------------------------------------------- 4. closure
    summary = read(os.path.join(rd, "summary.txt")).strip()
    sc.check("why=all markers seen" in summary, "the run stopped on the halt, not a cap", summary)
    post = read(os.path.join(rd, "postrun.txt"))
    sc.check("fsck.minix rc 0" in post, "fsck.minix -f after the run",
             [l for l in post.splitlines() if "fsck" in l][:2])
    sc.check("a2minix fsck rc 0" in post, "a2minix fsck after the run")
    sc.check("block0 identical" in post, "block 0 unchanged against the pin")
    blocker = read(os.path.join(rd, "disk2-blocker.txt"))
    sc.check("341-0027-a.p5 NOT FOUND" in blocker and "341-0028-a.rom NOT FOUND" in blocker,
             "the MAME Disk II blocker is recorded (both PROMs missing)",
             [l for l in blocker.splitlines() if "NOT FOUND" in l][:2])

    print("check-a2939: %d checks, %d failed" % (sc.passed + sc.failed, sc.failed))
    print("check-a2939: %s" % ("PASS" if sc.failed == 0 else "FAIL"))
    return 0 if sc.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Differential test: C fsck_core vs Go a2minix fsck (A2-699).

Usage: fsck_differential.py <a2minix-bin> <fsck_host_test-bin> <workdir>

Builds a clean Minix v2 image with the Go tool (small files, a nested
dir, and a 200 KiB file spanning single-indirect blocks), derives
corrupted copies byte-for-byte, then runs BOTH checkers on every image
(C first: Go's Close() rewrites s_state=1 via flushMeta, so Go must run
second or on its own copy). Prints an image x tool verdict table.

Verdicts must agree on clean/dirty for every case except the declared
divergence: `badstate` — this fsck faults s_state != clean (brief
requirement, A2-681 b59-0011) while Go's Fsck does not inspect s_state.
Exit 0 iff no undeclared mismatch.
"""
import os
import shutil
import struct
import subprocess
import sys


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True)


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    a2minix, ctest, work = sys.argv[1], sys.argv[2], sys.argv[3]
    os.makedirs(work, exist_ok=True)

    hello = os.path.join(work, "hello.txt")
    big = os.path.join(work, "big.bin")
    with open(hello, "w") as f:
        f.write("hello minix\n")
    with open(big, "wb") as f:
        f.write(b"M" * (200 * 1024))  # crosses into single-indirect

    clean = os.path.join(work, "clean.minix")
    for cmd in (
        [a2minix, "mkfs", "-2", "-n", "30", "-i", "128", "-z", "1024", clean],
        [a2minix, "put", clean, hello, "/HELLO"],
        [a2minix, "put", clean, big, "/BIG"],
        [a2minix, "mkdir", clean, "/SUB"],
        [a2minix, "put", clean, hello, "/SUB/NESTED"],
    ):
        r = run(cmd)
        if r.returncode != 0:
            print("setup failed:", cmd, r.stderr)
            return 1

    data = bytearray(open(clean, "rb").read())
    ninodes, _, imapb, zmapb, firstdata = struct.unpack_from("<HHHHH", data, 1024)
    itab_off = (2 + imapb + zmapb) * 1024

    def ino_off(ino):
        return itab_off + (ino - 1) * 64

    def set16(d, off, v):
        d[off:off + 2] = struct.pack("<H", v)

    def set32(d, off, v):
        d[off:off + 4] = struct.pack("<I", v)

    cases = []  # (name, mutator-or-None, declared_divergence)

    def m_badmagic(d):
        set16(d, 1024 + 16, 0x1234)

    def m_imapbit(d):
        d[2 * 1024] &= ~2  # clear imap bit 1 (root inode in use)

    def m_badzone(d):
        set32(d, ino_off(2) + 24, 99999)  # HELLO zone[0] out of range

    def m_badnlinks(d):
        set16(d, ino_off(2) + 2, 3)

    def m_badname(d):
        i = d.find(b"HELLO")
        assert i > 0
        d[i] = ord("/")

    def m_badstate(d):
        set16(d, 1024 + 18, 0)

    def m_baddotdot(d):
        set16(d, firstdata * 1024 + 32, 2)  # root '..' -> inode 2

    def m_zmapbit(d):
        z2, = struct.unpack_from("<I", d, ino_off(2) + 24)
        bit = z2 - firstdata + 1
        off = (2 + imapb) * 1024 + bit // 8
        d[off] &= ~(1 << (bit % 8))

    cases = [
        ("clean", None, False),
        ("badmagic", m_badmagic, False),
        ("imapbit", m_imapbit, False),
        ("badzone", m_badzone, False),
        ("badnlinks", m_badnlinks, False),
        ("badname", m_badname, False),
        ("baddotdot", m_baddotdot, False),
        ("zmapbit", m_zmapbit, False),
        ("badstate", m_badstate, True),
    ]

    mismatches = 0
    print("%-12s %-10s %-10s %s" % ("image", "go", "c-core", "detail"))
    for name, mut, declared in cases:
        verdicts = {}
        # Fresh copy per tool (Go Close rewrites metadata).
        for tool in ("c", "go"):
            d = bytearray(data)
            if mut:
                mut(d)
            p = os.path.join(work, "%s.%s.minix" % (name, tool))
            with open(p, "wb") as f:
                f.write(d)
            if tool == "c":
                r = run([ctest, p])
                verdicts["c"] = "clean" if r.returncode == 0 else "DIRTY"
                detail = r.stdout.strip()
            else:
                r = run([a2minix, "fsck", p])
                verdicts["go"] = "clean" if r.returncode == 0 else "DIRTY"
                detail = (r.stderr or r.stdout).strip().splitlines()
                detail = detail[0][:110] if detail else ""
            os.unlink(p)
        agree = verdicts["go"] == verdicts["c"]
        tag = "OK" if agree else ("KNOWN-DIVERGENCE" if declared else "MISMATCH")
        if not agree and not declared:
            mismatches += 1
        print("%-12s %-10s %-10s %s %s" % (name, verdicts["go"], verdicts["c"], tag, detail))

    print("declared divergence: badstate (C faults s_state!=clean per brief; "
          "Go Fsck does not inspect s_state and Close rewrites it to 1)")
    if mismatches:
        print("fsck_differential: %d UNDECLARED mismatch(es)" % mismatches)
        return 1
    print("fsck_differential: PASS (all verdicts agree except declared badstate)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

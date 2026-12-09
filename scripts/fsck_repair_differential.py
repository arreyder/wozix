#!/usr/bin/env python3
"""Repair differential: C fsck -p vs Go `a2minix fsck -repair` (A2-710).

Usage: fsck_repair_differential.py <a2minix-bin> <fsck_host_test-bin> <workdir>

Builds a clean Minix v2 image with the Go tool, derives mutated copies
for every repairable class (plus combined and fail-closed cases), runs
each tool's repair on its own fresh copy, then verifies on every
repaired image: fsck.minix -f exit 0, C read-only clean, Go fsck clean,
live files byte-for-byte identical (HELLO / BIG / SUB/NESTED), and
idempotency (second repair pass exits 0/clean with zero writes).
Fail-closed cases must refuse with the image byte-identical.
Exit 0 iff every row passes.
"""
import hashlib
import os
import struct
import subprocess
import sys


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True)


def sha(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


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
        f.write(b"M" * (200 * 1024))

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
    zones, = struct.unpack_from("<I", data, 1024 + 20)
    itab_off = (2 + imapb + zmapb) * 1024

    def ino_off(ino):
        return itab_off + (ino - 1) * 64

    def set16(d, off, v):
        d[off:off + 2] = struct.pack("<H", v)

    def set32(d, off, v):
        d[off:off + 4] = struct.pack("<I", v)

    def imap_bit(d, ino):
        return (d[2 * 1024 + ino // 8] >> (ino % 8)) & 1

    def free_inode(d):
        for ino in range(1, ninodes + 1):
            if not imap_bit(d, ino):
                return ino
        raise AssertionError("no free inode")

    def free_zone(d):
        zmap_off = (2 + imapb) * 1024
        for bit in range(1, zones - firstdata + 1):
            if not ((d[zmap_off + bit // 8] >> (bit % 8)) & 1):
                return firstdata + bit - 1
        raise AssertionError("no free zone")

    def ino_of(d, want):
        # HELLO is inode 2, BIG 3, SUB 4, NESTED 5 by construction order;
        # verify via the name size fields is overkill — creation order in
        # a2minix Put/Mkdir allocates sequentially (asserted in usage).
        return want

    def m_state(d):
        set16(d, 1024 + 18, 0)

    def m_nlinks(d):
        set16(d, ino_off(2) + 2, 7)

    def m_imapbit(d):
        d[2 * 1024 + 2 // 8] &= ~(1 << (2 % 8))

    def m_zmapstale(d):
        z = free_zone(d)
        bit = z - firstdata + 1
        off = (2 + imapb) * 1024 + bit // 8
        d[off] |= 1 << (bit % 8)

    def m_orphan(d):
        ino = free_inode(d)
        z = free_zone(d)
        off = ino_off(ino)
        d[off:off + 64] = b"\x00" * 64
        set16(d, off, 0o100644)
        set16(d, off + 2, 1)
        set32(d, off + 8, 4)
        set32(d, off + 24, z)
        d[2 * 1024 + ino // 8] |= 1 << (ino % 8)
        bit = z - firstdata + 1
        d[(2 + imapb) * 1024 + bit // 8] |= 1 << (bit % 8)

    def m_combined(d):
        m_state(d)
        m_nlinks(d)
        m_imapbit(d)
        m_zmapstale(d)

    def m_dupzone(d):
        hz, = struct.unpack_from("<I", d, ino_off(2) + 24)
        nz_off = ino_off(5)
        set32(d, nz_off + 24, hz)

    def m_badmagic(d):
        set16(d, 1024 + 16, 0x1234)

    cases = [
        ("clean", None, "clean"),
        ("stateonly", m_state, "repair"),
        ("nlinks", m_nlinks, "repair"),
        ("imapbit", m_imapbit, "repair"),
        ("zmapstale", m_zmapstale, "repair"),
        ("orphan", m_orphan, "repair"),
        ("combined", m_combined, "repair"),
        ("dupzone", m_dupzone, "refuse"),
        ("badmagic", m_badmagic, "refuse"),
    ]

    big_sha = sha(big)
    hello_bytes = open(hello, "rb").read()
    failures = 0

    def check_row(name, tool, path, expect):
        """Returns list of problems (empty = pass)."""
        probs = []
        if expect == "refuse":
            before = sha(path)
            if tool == "c":
                r = run([ctest, "-p", path])
                if r.returncode != 4:
                    probs.append("C rc=%d want 4 (%s)" % (r.returncode, r.stdout.strip()))
            else:
                r = run([a2minix, "fsck", "-repair", path])
                if r.returncode == 0:
                    probs.append("Go repaired a fail-closed image")
            if sha(path) != before:
                probs.append("image changed despite refusal")
            return probs

        # repair pass
        if tool == "c":
            r = run([ctest, "-p", path])
            want_rc = 0 if expect == "clean" else 1
            if r.returncode != want_rc:
                probs.append("C rc=%d want %d (%s)" % (r.returncode, want_rc, r.stdout.strip()))
        else:
            r = run([a2minix, "fsck", "-repair", path])
            if r.returncode != 0:
                probs.append("Go rc=%d (%s)" % (r.returncode, r.stderr.strip()[:120]))
            elif expect == "repair" and "repaired" not in r.stdout:
                probs.append("Go did not report repaired: %s" % r.stdout.strip())
            elif expect == "clean" and "clean" not in r.stdout:
                probs.append("Go did not report clean: %s" % r.stdout.strip())

        # external validator (if present)
        fm = run(["/sbin/fsck.minix", "-f", path])
        if fm.returncode != 0:
            probs.append("fsck.minix rc=%d: %s" % (fm.returncode, (fm.stdout + fm.stderr).strip()[:160]))

        # both read-only checkers clean
        r = run([ctest, path])
        if r.returncode != 0:
            probs.append("C RO not clean after repair: %s" % r.stdout.strip())
        r = run([a2minix, "fsck", path])
        if r.returncode != 0:
            probs.append("Go fsck not clean after repair: %s" % r.stderr.strip()[:120])

        # live files preserved
        r = run([a2minix, "cat", path, "/HELLO"])
        if r.returncode != 0 or r.stdout.encode() != hello_bytes:
            probs.append("HELLO changed")
        r = run([a2minix, "cat", path, "/SUB/NESTED"])
        if r.stdout.encode() != hello_bytes:
            probs.append("NESTED changed")
        r = run([a2minix, "cat", path, "/BIG"])
        if hashlib.sha256(r.stdout.encode()).hexdigest() != big_sha:
            probs.append("BIG changed")

        # idempotency: second pass, zero writes
        before = sha(path)
        if tool == "c":
            r = run([ctest, "-p", path])
            if r.returncode != 0:
                probs.append("C second pass rc=%d want 0" % r.returncode)
        else:
            r = run([a2minix, "fsck", "-repair", path])
            if r.returncode != 0 or "clean" not in r.stdout:
                probs.append("Go second pass not clean rc=%d out=%s" % (r.returncode, r.stdout.strip()))
        if sha(path) != before:
            probs.append("second pass wrote bytes")
        return probs

    print("%-12s %-6s %s" % ("image", "tool", "result"))
    for name, mut, expect in cases:
        for tool in ("c", "go"):
            d = bytearray(data)
            if mut:
                mut(d)
            p = os.path.join(work, "%s.%s.minix" % (name, tool))
            with open(p, "wb") as f:
                f.write(d)
            probs = check_row(name, tool, p, expect)
            os.unlink(p)
            status = "OK" if not probs else "FAIL: " + "; ".join(probs)
            if probs:
                failures += 1
            print("%-12s %-6s %s" % (name, tool, status))

    if failures:
        print("fsck_repair_differential: %d FAILING row(s)" % failures)
        return 1
    print("fsck_repair_differential: PASS (all rows)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

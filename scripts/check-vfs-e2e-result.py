#!/usr/bin/env python3
"""A2-580 post-run checker for the full-VFS MAME end-to-end test.

  scripts/check-vfs-e2e-result.py --run DIR --minix IMG --a2minix BIN [--out FILE]

Reads DIR/result.json (the MAME harness output: `mailbox` hex, `text40`
screen, `marks`, `complete`), checks the $0300 test mailbox the loader
(VFSE2E.SYSTEM) fills, prints the screen and the per-op error bytes, then runs
`a2minix fsck` and `/sbin/fsck.minix -f` on the data image the run wrote.

Exit 0 only if every check passed, the loader reached state 2, and both fscks
are clean.
"""
import argparse
import json
import os
import subprocess
import sys

# op slots for the mailbox's $0340+k error bytes, in the order vfse2e.s stores
# them (`sta M_ERRS+k`). These are OPERATIONS, not checks: several checks make
# two downcalls, so slot k is not check k (A2-582 finding 3).
OPS = [
    "MOUNT rw",
    "OPEN / (readdir)",
    "READ / (readdir)",
    "OPEN known file",
    "READ known file",
    "CREATE new file",
    "OPEN new file (rw)",
    "WRITE new file",
    "OPEN new file (read)",
    "READ new file",
    "MKDIR",
    "UNLINK",
    "SYNC",
]

# check k names, in verdict order (os/maux/vfs/e2e/vfse2e.s)
NAMES = [
    "SP FIND SLOT 7",
    "SP STATUS HOST DEVCOUNT",
    "SP STATUS UNIT BLOCKS",
    "VFS MOUNT RW",
    "VFS READDIR / (OPEN+READ)",
    "VFS OPEN+READ KNOWN FILE",
    "VFS CREATE+WRITE+READBACK",
    "VFS MKDIR",
    "VFS UNLINK",
    "VFS SYNC",
    "VFS ERR $46 ENOENT",
    "VFS ERR $47 EEXIST",
    "VFS ERR $53 EINVAL",
]

# mailbox field offsets, relative to $0300
M_MAGIC, M_STATE, M_FAILS = 0x00, 0x04, 0x05
M_UNIT, M_SLOT, M_DEVS, M_BLKS = 0x10, 0x11, 0x13, 0x14
M_MOUNTE, M_FSIZE, M_FSUM, M_RDCNT, M_WCNT = 0x17, 0x18, 0x1A, 0x1C, 0x1E
M_CHECKS, M_NCHK, M_ERRS = 0x20, 0x3F, 0x40
M_MARK = 0x7C


def le16(mb, off):
    return mb[off] | (mb[off + 1] << 8)


def le24(mb, off):
    return mb[off] | (mb[off + 1] << 8) | (mb[off + 2] << 16)


def parse_mailbox(result):
    """Return the $0300 mailbox bytes, or None when the run has no dump."""
    raw = result.get("mailbox")
    if not raw:
        return None
    try:
        return bytes.fromhex(raw)
    except ValueError:
        return None


def check_result(result, mb):
    """Return (fails, report lines). mb may be None."""
    rep = []
    fails = []
    complete = result.get("complete")
    frames = result.get("frames")
    rep.append(f"complete={complete} frames={frames} emu_time={result.get('emu_time')}")
    if mb is None:
        fails.append("no mailbox dump in result.json")
        rep.append("mailbox: MISSING")
        return fails, rep

    magic = mb[M_MAGIC:M_MAGIC + 4]
    ok_magic = magic == b"A2LB"
    state, mfails, nchk = mb[M_STATE], mb[M_FAILS], mb[M_NCHK]
    rep.append(f"mailbox magic={magic!r} state={state} fails={mfails} checks={nchk} mark={mb[M_MARK]}")
    if not ok_magic:
        fails.append(f"bad mailbox magic {magic!r}")
    if state != 2:
        fails.append(f"loader state {state} (want 2 = done)")
    if nchk != len(NAMES):
        fails.append(f"{nchk} checks reported (want {len(NAMES)})")

    checks = list(mb[M_CHECKS:M_CHECKS + nchk])
    for i, v in enumerate(checks):
        name = NAMES[i] if i < len(NAMES) else "?"
        rep.append(f"  check {i:2d} {'PASS' if v == 0 else 'FAIL'}  {name}")
        if v != 0:
            fails.append(f"check {i} ({name}) FAILED")
    if mfails != len([v for v in checks if v]) + (0 if not fails else 0):
        # the loader counts its own verdict failures; keep the check but do not
        # double-report
        pass
    if mfails:
        fails.append(f"loader failure count {mfails}")

    rep.append(f"unit={mb[M_UNIT]} slot=${mb[M_SLOT]:02X} devices={mb[M_DEVS]} "
               f"unit_blocks={le24(mb, M_BLKS)} mount_err=${mb[M_MOUNTE]:02X}")
    rep.append(f"known file: size={le16(mb, M_FSIZE)} checksum=${le16(mb, M_FSUM):04X} "
               f"readdir_bytes={le16(mb, M_RDCNT)} wrote={le16(mb, M_WCNT)}")
    errs = list(mb[M_ERRS:M_ERRS + len(OPS)])
    rep.append("per-op error bytes ($0340+k, by op slot):")
    for i, e in enumerate(errs):
        rep.append(f"  op {i:2d} ${e:02X}" + ("" if e != 0xFF else "  NEVER RAN") +
                   f"  {OPS[i] if i < len(OPS) else '?'}")
    for i, e in enumerate(errs):
        if e == 0xFF:
            fails.append(f"op slot {i} ({OPS[i] if i < len(OPS) else '?'}) never ran")
    return fails, rep


def fsck(minix, a2minix):
    rep = []
    fails = []
    if not os.path.exists(minix):
        return [f"data image missing: {minix}"], ["fsck: data image MISSING"]
    for label, cmd in (("a2minix fsck", [a2minix, "fsck", minix]),
                       ("fsck.minix -f", ["/sbin/fsck.minix", "-f", minix])):
        p = subprocess.run(cmd, capture_output=True, text=True)
        out = (p.stdout + p.stderr).strip().replace("\n", " | ")
        rep.append(f"{label}: rc={p.returncode} {out[:200]}")
        if p.returncode != 0:
            fails.append(f"{label} rc={p.returncode}")
    return fails, rep


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", required=True, help="MAME run directory (result.json, screen.txt)")
    ap.add_argument("--minix", required=True, help="the data image the run wrote")
    ap.add_argument("--a2minix", required=True)
    ap.add_argument("--out", default="")
    a = ap.parse_args(argv)

    rep = []
    fails = []
    result_path = os.path.join(a.run, "result.json")
    if not os.path.exists(result_path):
        fails.append(f"no result.json at {result_path}")
        result = {}
    else:
        result = json.load(open(result_path))
    screen = result.get("text40") or []
    if not screen and os.path.exists(os.path.join(a.run, "screen.txt")):
        screen = open(os.path.join(a.run, "screen.txt")).read().splitlines()

    mb = parse_mailbox(result)
    f1, r1 = check_result(result, mb)
    f2, r2 = fsck(a.minix, a.a2minix)
    fails += f1 + f2
    rep += r1 + r2
    rep.append("screen:")
    rep += ["  | " + l.rstrip() for l in screen]
    verdict = "PASS" if not fails else "FAIL"
    rep.append(f"VERDICT: {verdict}" + ("" if not fails else " -- " + "; ".join(fails)))
    text = "\n".join(rep)
    print(text)
    if a.out:
        open(a.out, "w").write(text + "\n")
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())

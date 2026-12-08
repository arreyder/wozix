#!/usr/bin/env python3
"""Fail if the patched maux flat kernel image runs into PT_HOLD.

The play kernel loads at $2000; its end is $2000 + file size. 0008 moved
PT_HOLD to $A3E8 and the build does not check the boundary (a draft
scheduler change ended at $A3EB and still built).

Usage: check-kernel-budget.py [--check-kledger] [PATCHED_MAUX_DIR]

--check-kledger additionally runs the patched kernel's scripts/check_kledger.py
(when present) and fails closed if docs/KLEDGER-TABLE.md is stale. It is off by
default, so existing callers stay fast and their behaviour is unchanged.

When the listing defines P1_VFS_BASE (maux patch 0016), the check also fails
if any assembled 3-byte instruction's absolute operand lands in a VFS
reservation: page 1 $0140-$017F or main $0800-$09FF. byelaunch.s is exempt:
it runs at bye time, after page 1 is saved and before it is restored. So is
procdev.s's one `jsr $0800`: patch 0018's VFS_BOOT entering the boot-only
VBOOT it loaded there, which is what the reservation is for.
"""
import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent


def check_budget(maux):
    """Return 0 when the flat image fits below PT_HOLD, else 1."""
    img = maux / "build/MAUXPLAY.SYSTEM"
    lst = (maux / "build/MAUXPLAY.SYSTEM_Output.txt").read_text(errors="replace")
    m = re.search(r"\|\s*PT_HOLD\s+equ\s+\$([0-9A-F]{4})", lst)
    if not m:
        sys.exit("kernel budget: PT_HOLD not found in the listing")
    hold = int(m[1], 16)
    end = 0x2000 + img.stat().st_size
    print(f"kernel budget: flat image ends ${end:04X}, PT_HOLD ${hold:04X}, {hold - end} bytes free")
    return 0 if end <= hold else 1


RESERVED = ((0x0140, 0x0180, "page-1 VFS windows"), (0x0800, 0x0A00, "VFS bounce"))
RESERVE_EXEMPT = ("../kernel/byelaunch.s",)
VBOOT_CALL = ("../kernel/procdev.s", 0x20, 0x0800)   # jsr VFS_BOUNCE (0018)
CODE3 = re.compile(r"^\s*\d+\s*\|\s*\d+\s+(\S+)\s+(\d+)\s*\|\s*Code\s*\|[^|]*\|[^|]*\|\s*3\s*\|"
                   r"\s*[0-9A-F]{2}/([0-9A-F]{4})\s*:\s*([0-9A-F]{2}) ([0-9A-F]{2}) ([0-9A-F]{2})\s*\|")


def check_reservations(maux):
    """Return 1 if kernel code addresses a VFS reservation (patch 0016+)."""
    lst = (maux / "build/MAUXPLAY.SYSTEM_Output.txt").read_text(errors="replace")
    if not re.search(r"\|\s*P1_VFS_BASE\s+equ\s", lst):
        return 0
    hits = []
    for line in lst.splitlines():
        m = CODE3.match(line)
        if not m or m[1] in RESERVE_EXEMPT or int(m[4], 16) & 0x0F == 0x0F:
            continue  # xF: 65C02 BBR/BBS (zp + rel, not absolute)
        target = int(m[6], 16) << 8 | int(m[5], 16)
        if (m[1], int(m[4], 16), target) == VBOOT_CALL:
            continue
        for lo, hi, what in RESERVED:
            if lo <= target < hi:
                hits.append(f"{m[1]}:{m[2]} ${m[3]} -> ${target:04X} ({what})")
    for h in hits:
        print(f"kernel budget: reservation violated: {h}", file=sys.stderr)
    print(f"kernel budget: VFS reservations $0140-$017F, $0800-$09FF: {len(hits)} kernel references")
    return 1 if hits else 0


def check_kledger(maux):
    """Run the patched kernel's KLEDGER check when present; 0 when absent."""
    checker = maux / "scripts/check_kledger.py"
    if not checker.is_file():
        print(f"kernel budget: --check-kledger: {checker} not present; skipped")
        return 0
    r = subprocess.run([sys.executable, "-B", str(checker)], cwd=str(maux))
    if r.returncode != 0:
        print(f"kernel budget: --check-kledger FAILED (rc={r.returncode}): "
              f"docs/KLEDGER-TABLE.md is stale", file=sys.stderr)
        return 1
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("patched_maux", nargs="?", default=None,
                    help="patched maux dir (default: third_party/src/maux-patched)")
    ap.add_argument("--check-kledger", action="store_true",
                    help="also run scripts/check_kledger.py and fail closed if docs/KLEDGER-TABLE.md is stale")
    a = ap.parse_args(argv)
    maux = pathlib.Path(a.patched_maux) if a.patched_maux else ROOT / "third_party/src/maux-patched"
    rc = check_budget(maux) | check_reservations(maux)
    if rc == 0 and a.check_kledger:
        rc = check_kledger(maux)
    return rc


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Fail if the patched maux flat kernel image runs into PT_HOLD.

The play kernel loads at $2000. Its exclusive end is $2000 + file size.
os/maux/build.sh checks the listing's PT_HOLD before copying play.po.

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


RESERVED = ((0x0140, 0x0180, "page-1 VFS windows"), (0x0800, 0x0A00, "VFS bounce"),
            (0x1000, 0x1300, "VRES (0018)"))
RESERVE_EXEMPT = ("../kernel/byelaunch.s",)
# 3-byte instructions whose absolute operand is a legitimate entry into a
# reserved window: (file, opcode, target). Any OTHER reference to the window
# is a violation. VBOOT_CALL is patch 0018's jsr into the VBOOT it just
# loaded at $0800; VRES_ENTRY is the three-entry VRES jump table that
# inc/proc.const.equ pins at $1000/$1003/$1006 (A2-612).
VBOOT_CALL = ("../kernel/procdev.s", 0x20, 0x0800)   # jsr VFS_BOUNCE (0018)
# A2-1294: the `bye -u N` chain-boot trampoline (src/kernel/byeunit.s)
# enters the boot block at $0801 exactly as the card ROM does after its
# READ_BLOCK -- it runs at bye time, like byelaunch.s -- and jumps to the
# resident glue's reboot ABI slot $101C (inc/direct.equ's DV_REBOOT, pinned
# by VRES's own layout asserts). Both are the ABI, not a stray reference.
BYEUNIT_CALLS = (("../kernel/byeunit.s", 0x4C, 0x0801),   # jmp the boot block
                 ("../kernel/byeunit.s", 0x4C, 0x101C))   # jmp DV_REBOOT
VRES_ENTRY = (("../kernel/procdev.s", 0x20, 0x1000),   # jsr VSEG_REQ
              ("../kernel/procdev.s", 0x20, 0x1003),   # jsr VSEG_NEW
              ("../kernel/procdev.s", 0x4C, 0x1006))   # jmp VSEG_PATH
# The VRES window needs two documented exemptions beyond the jump table:
#
#  * VRES_ABI -- the ABI header itself, VSEG_REQ $1000 / VSEG_NEW $1003 /
#    VSEG_PATH $1006 / VREQ $1009-$1018 (inc/proc.const.equ). The kernel
#    addresses VREQ's fields directly (VREQ+1, +2, +6, +7), so these
#    targets are inside the window by construction -- they ARE the ABI.
#  * VRES_ROW_EXEMPT -- playtestb.s, the play TEST program, not the kernel.
#    Its $1200-$1218 equates (R_SH_PID, R_DONE, R_ERR, ...) are the bank-1
#    aliases that leave Main $1000-$12FF free for VRES; an absolute operand
#    carries no bank, so a listing-only check cannot tell which it names.
# Everything else in the window ($101A-$11FF, $1219-$12FF), in any other
# module, is a violation.
VRES_ABI = (0x1000, 0x101A)
VRES_ROW_EXEMPT = ("playtestb.s",)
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
        if (m[1], int(m[4], 16), target) in (VBOOT_CALL, *VRES_ENTRY, *BYEUNIT_CALLS):
            continue
        if VRES_ABI[0] <= target < VRES_ABI[1] or m[1] in VRES_ROW_EXEMPT:
            if 0x1000 <= target < 0x1300:
                continue
        for lo, hi, what in RESERVED:
            if lo <= target < hi:
                hits.append(f"{m[1]}:{m[2]} ${m[3]} -> ${target:04X} ({what})")
    for h in hits:
        print(f"kernel budget: reservation violated: {h}", file=sys.stderr)
    where = ", ".join(f"${lo:04X}-${hi - 1:04X}" for lo, hi, _ in RESERVED)
    print(f"kernel budget: VFS reservations {where}: {len(hits)} kernel references")
    return 1 if hits else 0


# KLEDGER's teeth sub-check compares the NM image and its listing; without
# them check_kledger.py exits nonzero for a reason that has nothing to do
# with the table, so name the prerequisite instead of blaming the table
# (A2-612 N3; A2-604 N3 was the misleading "table is stale" for this case).
KLEDGER_PREREQS = ("build/MAUXNM.SYSTEM", "build/MAUXNM.SYSTEM_Output.txt")


def check_kledger(maux):
    """Run the patched kernel's KLEDGER check when present; 0 when absent."""
    checker = maux / "scripts/check_kledger.py"
    if not checker.is_file():
        print(f"kernel budget: --check-kledger: {checker} not present; skipped")
        return 0
    missing = [p for p in KLEDGER_PREREQS if not (maux / p).is_file()]
    if missing:
        print("kernel budget: --check-kledger FAILED: kledger teeth need "
              + " and ".join(missing) + " -- the NOT-built prerequisite(s) above are "
              "missing, so docs/KLEDGER-TABLE.md was NOT checked (it is not known "
              "to be stale). Build them with `os/maux/build.sh check-patched` "
              "(or `make -C <patched-maux> " + KLEDGER_PREREQS[0] + "`).",
              file=sys.stderr)
        return 1
    r = subprocess.run([sys.executable, "-B", str(checker)], cwd=str(maux))
    if r.returncode != 0:
        print(f"kernel budget: --check-kledger FAILED (rc={r.returncode}): "
              f"scripts/check_kledger.py failed -- if its output above is only the "
              f"table comparison, docs/KLEDGER-TABLE.md is stale", file=sys.stderr)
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
    maux = pathlib.Path(a.patched_maux).resolve() if a.patched_maux else ROOT / "third_party/src/maux-patched"
    rc = check_budget(maux) | check_reservations(maux)
    if rc == 0 and a.check_kledger:
        rc = check_kledger(maux)
    return rc


if __name__ == "__main__":
    sys.exit(main())

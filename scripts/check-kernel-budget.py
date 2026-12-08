#!/usr/bin/env python3
"""Fail if the patched maux flat kernel image runs into PT_HOLD.

The play kernel loads at $2000; its end is $2000 + file size. 0008 moved
PT_HOLD to $A3E8 and the build does not check the boundary (a draft
scheduler change ended at $A3EB and still built).

Usage: check-kernel-budget.py [--check-kledger] [PATCHED_MAUX_DIR]

--check-kledger additionally runs the patched kernel's scripts/check_kledger.py
(when present) and fails closed if docs/KLEDGER-TABLE.md is stale. It is off by
default, so existing callers stay fast and their behaviour is unchanged.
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
    rc = check_budget(maux)
    if rc == 0 and a.check_kledger:
        rc = check_kledger(maux)
    return rc


if __name__ == "__main__":
    sys.exit(main())

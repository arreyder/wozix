#!/usr/bin/env python3
"""Fail if the patched maux flat kernel image runs into PT_HOLD.

The play kernel loads at $2000; its end is $2000 + file size. 0008 moved
PT_HOLD to $A3E8 and the build does not check the boundary (a draft
scheduler change ended at $A3EB and still built). Usage:
check-kernel-budget.py [PATCHED_MAUX_DIR]"""
import pathlib, re, sys
root = pathlib.Path(__file__).resolve().parent.parent
maux = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else root / "third_party/src/maux-patched"
img = maux / "build/MAUXPLAY.SYSTEM"
lst = (maux / "build/MAUXPLAY.SYSTEM_Output.txt").read_text(errors="replace")
m = re.search(r"\|\s*PT_HOLD\s+equ\s+\$([0-9A-F]{4})", lst)
if not m:
    sys.exit("kernel budget: PT_HOLD not found in the listing")
hold = int(m[1], 16)
end = 0x2000 + img.stat().st_size
print(f"kernel budget: flat image ends ${end:04X}, PT_HOLD ${hold:04X}, {hold - end} bytes free")
sys.exit(0 if end <= hold else 1)

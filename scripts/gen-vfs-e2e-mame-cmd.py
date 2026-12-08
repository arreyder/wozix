#!/usr/bin/env python3
"""Print the A2-580 full-VFS end-to-end MAME command (Agent 3's lane).

  scripts/gen-vfs-e2e-mame-cmd.py --stage-dir DIR --unit N [--root DIR]
"""
import argparse
import os
import sys


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--stage-dir", required=True)
    ap.add_argument("--unit", type=int, default=2)
    ap.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    a = ap.parse_args(argv)
    O, u, root = a.stage_dir, a.unit, a.root
    print(f"""# A2-580 full-VFS end-to-end MAME command (Agent 3's lane).
# Boot volume = a2sd unit 1 (-hard1): VFSE2E.SYSTEM + B59VFS.BIN
# Data disk   = a2sd unit {u} (-hard{u}): the Minix v2 image
# The loader reads SmartPort unit {u} (VFSE2E_UNIT={u}) for the VFS.
# MAME writes to hard-disk images in place, so both disks are copied into the
# run directory first (exactly what scripts/emu-run.sh does for -i).
cd {root}
mkdir -p {O}/run
cp {O}/boot.po {O}/run/boot.hdv
cp {O}/minix.po {O}/run/data.hdv
mame apple2ee -rompath roms/mame -aux rw3 -sl2 "" -sl4 mockingboard -sl6 "" \\
     -sl7 a2sd -hard1 {O}/run/boot.hdv -hard{u} {O}/run/data.hdv \\
     -video none -sound none -nothrottle -skip_gameinfo -nomouse \\
     -cfg_directory {O}/run/cfg -snapview native -snapsize 560x192 \\
     -seconds_to_run 240 -snapshot_directory {O}/run -snapname snap \\
     -autoboot_script emulator/mame/harness.lua
python3 scripts/check-vfs-e2e-result.py --run {O}/run --minix {O}/run/data.hdv \\
    --a2minix {O}/a2minix --out {O}/verdict.txt""")
    return 0


if __name__ == "__main__":
    sys.exit(main())

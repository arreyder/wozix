#!/usr/bin/env python3
"""Print the A2-586 full-VFS end-to-end command (Agent 3's lane).

  scripts/gen-vfs-e2e-mame-cmd.py --stage-dir DIR --unit N [--root DIR]

The A2-582 rig: MAME's a2sd has ONE hard-disk image (`-listmedia` lists only
`harddisk`; there is no -hard1/-hard2) and MAME lives in the docker image, so
the run goes through scripts/emu-run.sh, which also supplies the harness
environment (A2_OUT, A2_FRAMES). The AppleIISd firmware exposes the SD card as
up to four 65,536-block SmartPort units, so unit N starts at card block
(N-1)*65536: the staged card holds the ProDOS boot volume as unit 1 and the
Minix image at card block 65536 as unit 2.
"""
import argparse
import os
import sys

UNIT_BLOCKS = 65536


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--stage-dir", required=True)
    ap.add_argument("--unit", type=int, default=2)
    ap.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    a = ap.parse_args(argv)
    O, u, root = a.stage_dir, a.unit, a.root
    if u != 2:
        print(f"# WARNING: the single-card rig puts the data disk on unit 2, not {u}", file=sys.stderr)
    print(f"""# A2-586 full-VFS end-to-end run (Agent 3's lane).
# One 64 MiB a2sd card (131,072 blocks): ProDOS boot volume as SmartPort unit 1,
# the Minix v2 image at card block {UNIT_BLOCKS} as unit {u} (so it owns its own
# block 0). The loader reads SmartPort unit {u} (VFSE2E_UNIT={u}).
# MAME's a2sd takes one hard-disk image and MAME is the docker image, so this
# goes through scripts/emu-run.sh, which supplies A2_OUT/A2_FRAMES.
cd {root}
rm -rf {O}/run
mkdir -p {O}/run
cp {O}/card.hdv {O}/run/card.hdv
scripts/emu-run.sh -i {O}/run/card.hdv -o {O}/run -p target \\\\
    -f "${{VFSE2E_FRAMES:-7200}}" -t "${{VFSE2E_SECONDS:-240}}" -e A2_CAPS=off
# emu-run.sh runs MAME on <out>/disk.hdv; cut unit {u} back out for the checker
dd if={O}/run/disk.hdv of={O}/run/data.hdv bs=512 skip={UNIT_BLOCKS} \\
    count=$(($(stat -c %s {O}/minix.po) / 512)) status=none
python3 scripts/check-vfs-e2e-result.py --run {O}/run --minix {O}/run/data.hdv \\\\
    --a2minix {O}/a2minix --out {O}/verdict.txt""")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""check-direct-mount.py [MAP] -- direct-build anchor for the mount table.

The Bank-59 VFS (pdos.c, A2-1391) publishes the SmartPort unit for the
page-1 upcall by writing Main $12FC (`sp_vfs_unit`, vfsp1_asm.s up_args).
That address is a constant in pdos.c (SP_VFS_UNIT); this gate fails if the
linker ever moves the symbol, so the two cannot drift apart silently.

usage: check-direct-mount.py [build/direct/obj/direct.map]
Exit 0 on PASS.
"""
import re
import sys
from pathlib import Path

MAP = Path(sys.argv[1] if len(sys.argv) > 1 else "build/direct/obj/direct.map")
if not MAP.exists():
    sys.exit("check-direct-mount: %s is missing (build the direct image first)" % MAP)

m = re.search(r"\bsp_vfs_unit\s+([0-9A-Fa-f]{4,8})\b", MAP.read_text())
if not m:
    sys.exit("check-direct-mount: sp_vfs_unit is not in %s" % MAP)
addr = int(m.group(1), 16)
if addr != 0x12FC:
    sys.exit("check-direct-mount: sp_vfs_unit is $%04X, pdos.c SP_VFS_UNIT is $12FC" % addr)
print("check-direct-mount: PASS sp_vfs_unit=$%04X (pdos.c SP_VFS_UNIT)" % addr)

#!/usr/bin/env python3
"""A2-829 regression census: msh must not link the splicing allocator.

Root cause (A2-828 boot2 trace): llvm-mos FreeChunk::remove splices the
free list through chunk link fields; one corrupted link made it write
chunk pointers over live code (sb_s tail at $4CC8 in the child bank),
producing the wild-return deaths. msh.c therefore overrides
malloc/free/realloc/calloc with a bump allocator (target builds only).

Gate: (1) source census -- the override exists under #ifndef MSH_HOST;
(2) binary census -- the built msh ELF carries no FreeChunk::remove
symbol and its malloc references msh_heap_cur.
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "apps/maux/msh.c"
ELF = ROOT / "build/bin/maux-llvm/msh.bin.elf"
OBJDUMP = ROOT / "toolchains/.install/llvm-mos-repaired.rc1/bin/llvm-objdump"


def main() -> int:
    fails = []
    text = SRC.read_text(errors="replace")
    guard = text.find("#ifndef MSH_HOST")
    body = text[guard:] if guard >= 0 else ""
    for needle in ("void *malloc(size_t", "void free(void *p)",
                   "void *realloc(void *p", "void *calloc(size_t",
                   "msh_heap_cur"):
        if needle not in body:
            fails.append(f"source: missing {needle!r} in target-only override")
    if not ELF.exists():
        fails.append(f"binary: {ELF} missing (build msh.bin first)")
    else:
        out = subprocess.run([str(OBJDUMP), "-t", str(ELF)],
                             capture_output=True, text=True)
        syms = out.stdout
        if "FreeChunk6remove" in syms:
            fails.append("binary: FreeChunk::remove symbol present (splicing allocator linked)")
        if "msh_heap_cur" not in syms:
            fails.append("binary: msh_heap_cur absent (bump allocator not linked)")
    if fails:
        for f in fails:
            print(f"FAIL {f}")
        return 1
    print("PASS check-msh-alloc: bump allocator linked, no FreeChunk::remove")
    return 0


if __name__ == "__main__":
    sys.exit(main())

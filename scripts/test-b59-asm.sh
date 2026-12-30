#!/usr/bin/env bash
# test-b59-asm.sh -- A2-890: the VFS bank's assembly helpers against their C
# references, under mos-sim. HOST only. SKIPs without the llvm-mos toolchain.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
L="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
if [ ! -x "$L/mos-sim-clang" ] || ! command -v mos-sim >/dev/null; then
    echo "test-b59-asm: SKIP (needs the llvm-mos toolchain and mos-sim)"
    exit 0
fi
W="$ROOT/build/b59-asm-test"
rm -rf "$W"
mkdir -p "$W"
# A2-3646: validate the asm's hardcoded structure offsets against the exact
# generated Bank-59 VFS headers, not a fake copy of the layout.
scripts/direct-vfs-src.sh "$W/vfs"
"$L/mos-sim-clang" -mcpu=mos65c02 -Oz -fno-lto \
    -I "$W/vfs/os/maux/vfs" -c -o "$W/asm_test_layout.o" \
    os/maux/direct/test/asm_test_layout.c
"$L/mos-sim-clang" -mcpu=mos65c02 -Oz -fno-lto -c -o "$W/b59asm.o" os/maux/direct/b59asm.s
# A2-3699: -fno-jump-tables is the A2-1256 mos-sim workaround, not a code
# change. mos-sim applies the NMOS JMP (abs) page-wrap to JMP (abs,X);
# llvm-mos emits page-crossing jump tables for the 65C02, and the smaller
# Bank-59 asm moved the test's jump table onto 0x7aff in mos-sim's layout.
"$L/mos-sim-clang" -mcpu=mos65c02 -Os -fno-jump-tables -o "$W/asm_test" os/maux/direct/test/asm_test.c "$W/b59asm.o"
out=$(mos-sim --cmos "$W/asm_test" || true)
echo "$out"
case "$out" in *", 0 failed"*) echo "test-b59-asm: PASS" ;; *) echo "test-b59-asm: FAIL"; exit 1 ;; esac

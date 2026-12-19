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
"$L/mos-sim-clang" -mcpu=mos65c02 -Oz -fno-lto -c -o "$W/b59asm.o" os/maux/direct/b59asm.s
"$L/mos-sim-clang" -mcpu=mos65c02 -Os -o "$W/asm_test" os/maux/direct/test/asm_test.c "$W/b59asm.o"
out=$(mos-sim --cmos "$W/asm_test" || true)
echo "$out"
case "$out" in *", 0 failed"*) echo "test-b59-asm: PASS" ;; *) echo "test-b59-asm: FAIL"; exit 1 ;; esac

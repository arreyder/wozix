#!/usr/bin/env bash
# Focused qualification harness for lightweight (ministdio) vs full (stdio-full)
# stdio compatibility on LLVM-MOS plus cc65 parity control.
#
# Verifies:
#   1. Linker symbol isolation:
#      - cstdiom.bin (no fopen): links weak ministdio (NO fopen / _stdio_closeall)
#      - cstdiof.bin (-DFORCE_FULL_STDIO): links STRONG stdio-full (fopen + _stdio_closeall)
#   2. zflag-scan2.py clean on both LLVM-MOS test binaries
#   3. Live MAME 0.285 execution of all three binaries (cstdiom, cstdiof, cstdioc):
#      buffering, fflush, error handling, redirection, fork/spawn, mixed linkage
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

LLVM="${LLVM_MOS:-$ROOT/toolchains/.install/llvm-mos-repaired/bin}"
[ -x "$LLVM/llvm-nm" ] || LLVM="$ROOT/toolchains/.install/llvm-mos/bin"
ACX="$ROOT/toolchains/.install/bin/acx"
OUT="$ROOT/build/emu/stdio-compat"
mkdir -p "$OUT" "$ROOT/build/bin/maux" "$ROOT/build/bin/maux-llvm"

EMU=0
for arg in "$@"; do
    case "$arg" in
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,9p' "$0"; exit 0 ;;
        *) echo "test-stdio-compat: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

make tools maux-sdk >/dev/null

# 1. Build lightweight LLVM-MOS (ministdio), full/mixed LLVM-MOS (stdio-full), and cc65 control
sdk/maux/bin/mos-maux-clang -Os -Wl,-Map="$OUT/cstdiom.map" \
    -o "$OUT/cstdiom.bin" apps/maux/cstdio.c
sdk/maux/bin/mos-maux-clang -Os -DFORCE_FULL_STDIO -Wl,-Map="$OUT/cstdiof.map" \
    -o "$OUT/cstdiof.bin" apps/maux/cstdio.c
sdk/maux/bin/maux-cl65 -Oirs -DFORCE_FULL_STDIO \
    -o "$OUT/cstdioc.bin" -m "$OUT/cstdioc.map" apps/maux/cstdio.c

echo "=== Binary sizes ==="
ls -l "$OUT/cstdiom.bin" "$OUT/cstdiof.bin" "$OUT/cstdioc.bin"

# 2. Verify linker symbol expectations (weak ministdio vs strong stdio-full)
echo "=== Symbol linkage checks ==="
if "$LLVM/llvm-nm" "$OUT/cstdiom.bin.elf" | grep -qE ' (fopen|_stdio_closeall)$'; then
    echo "ERROR: cstdiom.bin unexpectedly pulled stdio-full (fopen/_stdio_closeall)!" >&2
    exit 1
fi
"$LLVM/llvm-nm" "$OUT/cstdiom.bin.elf" | grep -q ' ministdio_fini$' || {
    echo "ERROR: cstdiom.bin did not link ministdio_fini!" >&2
    exit 1
}
"$LLVM/llvm-nm" "$OUT/cstdiof.bin.elf" | grep -q ' _stdio_closeall$' || {
    echo "ERROR: cstdiof.bin did not pull STRONG stdio-full (_stdio_closeall)!" >&2
    exit 1
}
echo "Linkage checks PASS: cstdiom=ministdio (no fopen/_stdio_closeall), cstdiof=stdio-full (strong override)"

# 3. Verify zflag-scan2.py clean on both LLVM-MOS test binaries
"$LLVM/llvm-objdump" -d "$OUT/cstdiom.bin.elf" > "$OUT/cstdiom.dis"
"$LLVM/llvm-objdump" -d "$OUT/cstdiof.bin.elf" > "$OUT/cstdiof.dis"
if [ -f benchmarks/integ/zflag-scan2.py ]; then
    python3 benchmarks/integ/zflag-scan2.py "$OUT/cstdiom.dis" "$OUT/cstdiof.dis" | tee "$OUT/zflag.txt"
    grep -q 'zflag-scan2: 0 hit(s)' "$OUT/zflag.txt"
else
    echo "test-stdio-compat: skip zflag-scan2 (benchmarks/integ not shipped)"
fi

# 4. Stage onto patched maux disk and execute all three binaries in MAME 0.285
cp "$ROOT/build/disks/maux-patched.po" "$OUT/stdio-compat.po"
"$ACX" import -d "$OUT/stdio-compat.po" --raw -t BIN -a 0x0800 --dir=BIN -n CSTDIOM "$OUT/cstdiom.bin" >/dev/null
"$ACX" import -d "$OUT/stdio-compat.po" --raw -t BIN -a 0x0800 --dir=BIN -n CSTDIOF "$OUT/cstdiof.bin" >/dev/null
"$ACX" import -d "$OUT/stdio-compat.po" --raw -t BIN -a 0x0800 --dir=BIN -n CSTDIOC "$OUT/cstdioc.bin" >/dev/null
"$ROOT/build/tools/a2disk" normalize "$OUT/stdio-compat.po"

if ((!EMU)); then
    echo "test-stdio-compat: HOST-only PASS (linkage + zflag + staged; pass --emu for MAME)"
    exit 0
fi

scripts/emu-run.sh -i "$OUT/stdio-compat.po" -o "$OUT/run" -f 4200 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2600 \
    -k $'cstdiom; cstdiof; cstdioc\r'

"$ROOT/build/tools/a2screen" "$OUT/run/snap.png" | tee "$OUT/screen80.txt"
if grep -q 'FAIL' "$OUT/screen80.txt"; then
    echo "ERROR: CSTDIO failure detected on screen!" >&2
    exit 1
fi
grep -q 'CSTDIO OK .* (llvm-mini)' "$OUT/screen80.txt"
grep -q 'CSTDIO OK .* (llvm-full)' "$OUT/screen80.txt"
grep -q 'CSTDIO OK .* (cc65)' "$OUT/screen80.txt"
echo "test-stdio-compat: PASS (llvm-mini, llvm-full, cc65)"

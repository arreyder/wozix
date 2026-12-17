#!/usr/bin/env bash
# Build and run apps/maux/ctrunc.c under BOTH LLVM-MOS and cc65 in MAME 0.285
# (4 MiB RAMWorks so SYS_POOL has 16 pool banks to exercise T7 bm_alloc wrap).
# Pass --expect-repro to observe failures on an unpatched SDK without failing.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
OUT="$ROOT/build/emu/sdk-trunc"
mkdir -p "$OUT"

EXPECT_REPRO=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --expect-repro) EXPECT_REPRO=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,4p' "$0"; exit 0 ;;
        *) echo "test-sdk-truncation: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

echo "=== Building ctrunc (LLVM-MOS & cc65) ==="
sdk/maux/bin/mos-maux-clang -Os -o "$OUT/ctruncl.bin" apps/maux/ctrunc.c
sdk/maux/bin/maux-cl65 -O -o "$OUT/ctruncc.bin" apps/maux/ctrunc.c
ls -l "$OUT/ctruncl.bin" "$OUT/ctruncc.bin"

cp "$ROOT/build/disks/maux-patched.po" "$OUT/sdk-trunc.po"
"$ACX" import -d "$OUT/sdk-trunc.po" --raw -t BIN -a 0x0800 --dir=BIN -n CTRUNCL "$OUT/ctruncl.bin" >/dev/null
"$ACX" import -d "$OUT/sdk-trunc.po" --raw -t BIN -a 0x0800 --dir=BIN -n CTRUNCC "$OUT/ctruncc.bin" >/dev/null
"$ROOT/build/tools/a2disk" normalize "$OUT/sdk-trunc.po"

if ((!EMU)); then
    echo "test-sdk-truncation: HOST-only PASS (staged $OUT/sdk-trunc.po; pass --emu for MAME)"
    exit 0
fi

scripts/emu-run.sh -i "$OUT/sdk-trunc.po" -o "$OUT/run" -f 4500 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2800 -e A2_RW_BANKS=64 \
    -k $'ctruncl\rctruncc\r'
"$ROOT/build/tools/a2screen" "$OUT/run/snap.png" | tee "$OUT/screen80.txt"

if ((EXPECT_REPRO)); then
    grep -q 'CTRUNC FAILED' "$OUT/screen80.txt"
    echo "test-sdk-truncation (--expect-repro): DEFECTS REPRODUCED"
else
    if grep -q 'FAIL:' "$OUT/screen80.txt"; then
        echo "ERROR: ctrunc failures detected" >&2
        exit 1
    fi
    test "$(grep -c 'CTRUNC OK' "$OUT/screen80.txt")" -eq 2
    echo "test-sdk-truncation: PASS (LLVM-MOS + cc65)"
fi

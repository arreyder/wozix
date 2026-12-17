#!/usr/bin/env bash
# Controlled RAMWorks memory-constrained qualification across 1 MiB (16 banks),
# 2 MiB (32 banks), 4 MiB (64 banks), and 8 MiB (128 banks) in MAME 0.285.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
OUT="$ROOT/build/emu/mem-exhaust"
mkdir -p "$OUT"

sdk/maux/bin/mos-maux-clang -Os -Wl,-Map="$OUT/cmemstress.map" \
    -o "$OUT/cmemstress.bin" apps/maux/cmemstress.c

cp "$ROOT/build/disks/maux-patched.po" "$OUT/memstress.po"
"$ACX" import -d "$OUT/memstress.po" --raw -t BIN -a 0x0800 --dir=BIN -n CMEMSTRESS "$OUT/cmemstress.bin" >/dev/null
"$ROOT/build/tools/a2disk" normalize "$OUT/memstress.po"

EMU=0
BANKS_LIST=""
for arg in "$@"; do
    case "$arg" in
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,3p' "$0"; exit 0 ;;
        *) BANKS_LIST="$BANKS_LIST $arg" ;;
    esac
done
BANKS_LIST="${BANKS_LIST:-16 32 64 128}"

if ((!EMU)); then
    echo "test-mem-exhaust: HOST-only PASS (staged $OUT/memstress.po; pass --emu for the MAME banks)"
    exit 0
fi

for B in $BANKS_LIST; do
    RUN="$OUT/banks-$B"
    echo "=== Running cmemstress with A2_RW_BANKS=$B ($((B * 64 / 1024)) MiB) ==="
    scripts/emu-run.sh -i "$OUT/memstress.po" -o "$RUN" -f 9500 \
        -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=8000 \
        -e "A2_RW_BANKS=$B" \
        -k $'cmemstress\r'
    "$ROOT/build/tools/a2screen" "$RUN/snap.png" | tee "$RUN/screen80.txt"
    if grep -q 'FAIL' "$RUN/screen80.txt"; then
        echo "ERROR: cmemstress failed for A2_RW_BANKS=$B" >&2
        exit 1
    fi
    grep -q 'CMEMSTRESS OK' "$RUN/screen80.txt"
done
echo "test-mem-exhaust: PASS for banks=[$BANKS_LIST]"

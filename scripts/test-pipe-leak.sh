#!/usr/bin/env bash
# Regression suite for Patch 0011 (PRC_PIPE atomic rollback in process2.s).
#
# Runs apps/maux/cpipeleak.c across:
#   - 1 MiB (A2_RW_BANKS=16), 2 MiB (32), 4 MiB (64), and 8 MiB (128) RAMWorks
#     on build/disks/maux-patched.po (must PASS 100% on all configurations).
#   - Optional --repro-stock: also runs on unmodified third_party/cache/maux-1.0.po
#     to demonstrate the upstream boot-lifetime leak reproduction.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
OUT="$ROOT/build/emu/pipe-leak"
mkdir -p "$OUT"

sdk/maux/bin/mos-maux-clang -Os -Wl,-Map="$OUT/cpipeleak.map" \
    -o "$OUT/cpipeleak.bin" apps/maux/cpipeleak.c

REPRO_STOCK=0
EMU=0
BANKS_LIST="16 32 64 128"
for arg in "$@"; do
    case "$arg" in
        --repro-stock) REPRO_STOCK=1 ;;
        --emu)         EMU=1 ;;
        *)             BANKS_LIST="$arg" ;;
    esac
done


cp "$ROOT/build/disks/maux-patched.po" "$OUT/patched.po"
"$ACX" import -d "$OUT/patched.po" --raw -t BIN -a 0x0800 --dir=BIN -n CPIPELEAK "$OUT/cpipeleak.bin" >/dev/null
"$ROOT/build/tools/a2disk" normalize "$OUT/patched.po"

if ((!EMU)); then
    echo "test-pipe-leak: HOST-only PASS (staged $OUT/patched.po; pass --emu for the MAME banks)"
    exit 0
fi

if ((REPRO_STOCK && EMU)); then
    echo "=== Upstream reproduction on UNMODIFIED stock maux-1.0.po (expect FAIL) ==="
    cp "$ROOT/third_party/cache/maux-1.0.po" "$OUT/stock.po"
    "$ACX" import -d "$OUT/stock.po" --raw -t BIN -a 0x0800 --dir=BIN -n CPIPELEAK "$OUT/cpipeleak.bin" >/dev/null
    "$ROOT/build/tools/a2disk" normalize "$OUT/stock.po"
    scripts/emu-run.sh -i "$OUT/stock.po" -o "$OUT/run-stock" -f 4500 \
        -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=3200 -e A2_RW_BANKS=64 \
        -k $'cpipeleak\r'
    "$ROOT/build/tools/a2screen" "$OUT/run-stock/snap.png" | tee "$OUT/run-stock/screen80.txt"
    grep -q 'CPIPELEAK FAILED' "$OUT/run-stock/screen80.txt"
    echo "Confirmed upstream leak reproduction on stock maux-1.0.po"
fi

for B in $BANKS_LIST; do
    RUN="$OUT/banks-$B"
    echo "=== Patched kernel cpipeleak with A2_RW_BANKS=$B ($((B * 64 / 1024)) MiB) ==="
    scripts/emu-run.sh -i "$OUT/patched.po" -o "$RUN" -f 4500 \
        -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=3200 -e "A2_RW_BANKS=$B" \
        -k $'cpipeleak\r'
    "$ROOT/build/tools/a2screen" "$RUN/snap.png" | tee "$RUN/screen80.txt"
    if grep -q 'FAIL' "$RUN/screen80.txt"; then
        echo "ERROR: cpipeleak failed on patched kernel for A2_RW_BANKS=$B" >&2
        exit 1
    fi
    grep -q 'CPIPELEAK OK' "$RUN/screen80.txt"
done
echo "test-pipe-leak: PASS for banks=[$BANKS_LIST]"

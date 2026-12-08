#!/usr/bin/env bash
# A2-554: HOST-only runner for the Bank-59 mailbox VFS dispatcher.
#
#   scripts/test-minix-vfs-disp.sh
#
# Builds cmd/a2minix, runs the gcc mailbox end-to-end test (full lifecycle via
# the 16-byte wire mailbox, then a2minix fsck + /sbin/fsck.minix -f + a2minix
# cat), re-runs the RO/RW/ProDOS regressions, builds the maux SDK, and records
# the combined Bank-59 llvm-mos footprint against the 28 KiB .text cap and the
# 64 KiB Bank-59 budget. Zero MAME/Docker.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export GOFLAGS="${GOFLAGS:--buildvcs=false}"
LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
[ -x "$LLVM/mos-common-clang" ] || { echo "test-minix-vfs-disp: llvm-mos missing at $LLVM" >&2; exit 1; }
[ -x /sbin/fsck.minix ] || { echo "test-minix-vfs-disp: /sbin/fsck.minix missing" >&2; exit 1; }

WORK=$(mktemp -d /tmp/wozix-554.XXXXXX)
trap 'rm -rf "$WORK"' EXIT

echo "== build cmd/a2minix =="
mkdir -p "$ROOT/build"
go build -o "$WORK/a2minix" ./cmd/a2minix
echo "a2minix: $("$WORK/a2minix" 2>&1 | head -1)"

echo "== gcc mailbox end-to-end test =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/vfs" \
    -o "$WORK/vfs_disp_host_test" \
    "$ROOT/os/maux/vfs/vfs_disp_host_test.c" \
    "$ROOT/os/maux/vfs/vfs_disp.c" \
    "$ROOT/os/maux/vfs/minix_rw.c" "$ROOT/os/maux/vfs/minix_ro.c"
"$WORK/vfs_disp_host_test" "$WORK" "$WORK/a2minix"

echo "== RO regression =="
bash scripts/test-minix-ro-vfs.sh
echo "== RW regression =="
bash scripts/test-minix-rw-vfs.sh
echo "== ProDOS regression =="
bash scripts/test-prodos-ro-pdcp.sh

echo "== make maux-sdk (0 warnings expected) =="
make maux-sdk >"$WORK/maux-sdk.log" 2>&1
echo "maux-sdk warnings=$(grep -icE ': warning:' "$WORK/maux-sdk.log") errors=$(grep -icE ': error:' "$WORK/maux-sdk.log")"
grep -iE ': (warning|error):' "$WORK/maux-sdk.log" | head || true

echo "== Bank-59 llvm-mos footprint (mos-common-clang -mcpu=mos65c02 -Oz -fno-lto) =="
for OPT in -Os -Oz; do
    for SRC in minix_ro minix_rw vfs_disp; do
        "$LLVM/mos-common-clang" -mcpu=mos65c02 "$OPT" -fno-lto -Wall -Wextra -Werror \
            -ffunction-sections -fdata-sections -c \
            -o "$WORK/$SRC${OPT}.o" "$ROOT/os/maux/vfs/$SRC.c"
    done
    echo "--- $OPT ---"
    "$LLVM/llvm-size" -A "$WORK/minix_ro${OPT}.o" "$WORK/minix_rw${OPT}.o" "$WORK/vfs_disp${OPT}.o"
    "$LLVM/llvm-size" -A "$WORK/minix_ro${OPT}.o" "$WORK/minix_rw${OPT}.o" "$WORK/vfs_disp${OPT}.o" | awk -v O="$OPT" '
        /\.text/   { t += $2 }
        /\.rodata/ { r += $2 }
        /\.data/   { d += $2 }
        /\.bss/    { b += $2 }
        END {
            used = t + r + d + b;
            printf "BANK59(%s): .text=%d .rodata=%d .data=%d .bss=%d used=%d\n", O, t, r, d, b, used;
            printf "BANK59(%s): .text cap 28672 -> %s (%d free); 64K budget -> %d free\n", O,
                   (t <= 28672 ? "OK" : "OVER"), 28672 - t, 65536 - used;
        }'
done

echo "test-minix-vfs-disp: PASS (0 MAME)"

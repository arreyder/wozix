#!/usr/bin/env bash
# A2-547: HOST-only runner for the 65C02 read-write Minix v2 VFS core.
#
#   scripts/test-minix-rw-vfs.sh
#
# Builds cmd/a2minix, makes an a2minix-built AND a /sbin/mkfs.minix -2 -n 30
# image, runs the gcc RW differential stress test (both images must end
# fsck-clean under a2minix fsck AND /sbin/fsck.minix -f, files byte-exact vs
# `a2minix cat`), then records the llvm-mos .text/.rodata/.bss footprint for
# the combined RO+RW VFS against the 64 KiB Bank 59 budget. Zero MAME/Docker.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export GOFLAGS="${GOFLAGS:--buildvcs=false}"

LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
[ -x "$LLVM/mos-common-clang" ] || { echo "test-minix-rw-vfs: llvm-mos missing at $LLVM" >&2; exit 1; }
[ -x /sbin/mkfs.minix ] || { echo "test-minix-rw-vfs: /sbin/mkfs.minix missing" >&2; exit 1; }
[ -x /sbin/fsck.minix ] || { echo "test-minix-rw-vfs: /sbin/fsck.minix missing" >&2; exit 1; }

WORK=$(mktemp -d /tmp/wozix-547.XXXXXX)
trap 'rm -rf "$WORK"' EXIT

echo "== build cmd/a2minix =="
mkdir -p "$ROOT/build"
go build -o "$WORK/a2minix" ./cmd/a2minix
echo "a2minix: $("$WORK/a2minix" 2>&1 | head -1)"

echo "== generate images =="
"$WORK/a2minix" mkfs -2 -n 30 -i 352 -z 1024 "$WORK/host.img"
echo "host.img: a2minix mkfs -2 -n 30 -i 352 -z 1024"
dd if=/dev/zero of="$WORK/rev.img" bs=1024 count=1024 status=none
/sbin/mkfs.minix -2 -n 30 "$WORK/rev.img" >/dev/null
echo "rev.img: /sbin/mkfs.minix -2 -n 30"

echo "== gcc RW differential stress test =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/vfs" \
    -o "$WORK/minix_rw_host_test" \
    "$ROOT/os/maux/vfs/minix_rw_host_test.c" \
    "$ROOT/os/maux/vfs/minix_rw.c" "$ROOT/os/maux/vfs/minix_ro.c"
"$WORK/minix_rw_host_test" "$WORK" "$WORK/a2minix"

echo "== llvm-mos footprint (mos-common-clang -mcpu=mos65c02 -fno-lto) =="
for OPT in -Os -Oz; do
    for SRC in minix_ro minix_rw; do
        "$LLVM/mos-common-clang" -mcpu=mos65c02 "$OPT" -fno-lto -Wall -Wextra -Werror \
            -ffunction-sections -fdata-sections -c \
            -o "$WORK/$SRC${OPT}.o" "$ROOT/os/maux/vfs/$SRC.c"
    done
    echo "--- $OPT ---"
    "$LLVM/llvm-size" -A "$WORK/minix_ro${OPT}.o" "$WORK/minix_rw${OPT}.o"
    "$LLVM/llvm-size" -A "$WORK/minix_ro${OPT}.o" "$WORK/minix_rw${OPT}.o" | awk -v O="$OPT" '
        /\.text/   { t += $2 }
        /\.rodata/ { r += $2 }
        /\.bss/    { b += $2 }
        END { printf "TOTAL(%s RO+RW): .text=%d .rodata=%d .bss=%d bank59_headroom=%d\n", O, t, r, b, 65536-(t+r+b) }'
done

echo "test-minix-rw-vfs: PASS (0 MAME)"

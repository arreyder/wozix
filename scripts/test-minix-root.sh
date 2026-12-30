#!/usr/bin/env bash
# A2-729: HOST-only round-trip smoke for the populated Minix v2 root image.
#
#   scripts/test-minix-root.sh
#
# Requires build/disks/maux-root.minix (scripts/build-minix-root.sh).
# Builds cmd/a2minix, compiles the gcc smoke test against the tree's
# os/maux/vfs RW core, runs it on a disposable copy of the root image
# (mount/stat/read-byte-exact/create+write+sync in /tmp), then proves the
# mutated copy with a2minix fsck + /sbin/fsck.minix -f. The delivered
# maux-root.minix itself is never written. Zero MAME/Docker.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

: "${TMPDIR:=$ROOT/build/tmp}"; export TMPDIR; mkdir -p "$TMPDIR"
: "${GOCACHE:=$ROOT/build/tmp/gocache}"; export GOCACHE; mkdir -p "$GOCACHE"
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

IMG="$ROOT/build/disks/maux-root.minix"
STAGED="$ROOT/build/bin/maux-llvm/httpget.bin"
[ -f "$IMG" ] || { echo "test-minix-root: $IMG missing (run scripts/build-minix-root.sh)" >&2; exit 1; }
[ -f "$STAGED" ] || { echo "test-minix-root: staged httpget.bin missing at $STAGED" >&2; exit 1; }

WORK=$(mktemp -d "$TMPDIR/a2-729-root.XXXXXX")
trap 'rm -rf "$WORK"' EXIT

echo "== build cmd/a2minix =="
go build -o "$WORK/a2minix" ./cmd/a2minix

echo "== gcc VFS root round-trip smoke (on a copy) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/vfs" \
    -o "$WORK/minix_root_host_test" \
    "$ROOT/os/maux/vfs/minix_root_host_test.c" \
    "$ROOT/os/maux/vfs/minix_rw.c" "$ROOT/os/maux/vfs/minix_ro.c"
cp "$IMG" "$WORK/root-copy.minix"
"$WORK/minix_root_host_test" "$WORK/root-copy.minix" "$STAGED"

echo "== fsck the mutated copy =="
"$WORK/a2minix" fsck "$WORK/root-copy.minix"
if command -v fsck.minix >/dev/null 2>&1; then
    fsck.minix -f "$WORK/root-copy.minix"
    echo "fsck.minix -f PASS"
else
    echo "fsck.minix not present on host; skipped"
fi

echo "test-minix-root: PASS (0 MAME invocations)"

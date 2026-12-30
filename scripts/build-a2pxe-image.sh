#!/usr/bin/env bash
# build-a2pxe-image.sh -- A2-935: build a2pxe.po, the 140 KiB network boot volume, twice
# and compare. HOST only: it writes files and checks them; it boots nothing.
#
#   scripts/build-a2pxe-image.sh [--out FILE] [a2pxe_image.py options: --ip --server --mac ...]
#
# Anything after --out FILE goes to scripts/a2pxe_image.py (network configuration).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

OUT="$ROOT/build/disks/a2pxe.po"
if [[ ${1:-} == --out ]]; then OUT=${2:?--out needs a file}; shift 2; fi
B="$ROOT/build/a2pxe"
mkdir -p "$B" "$(dirname "$OUT")"
make -s -j"$(stage_jobs)" "$B/a2pxe.bin" "$ROOT/build/a2boot/stage1.bin"
python3 -I -B scripts/a2pxe_image.py --stage1 "$ROOT/build/a2boot/stage1.bin" \
    --loader "$B/a2pxe.bin" --out "$OUT" "$@"
python3 -I -B scripts/a2pxe_image.py --stage1 "$ROOT/build/a2boot/stage1.bin" \
    --loader "$B/a2pxe.bin" --out "$B/again.po" "$@" >/dev/null
cmp "$OUT" "$B/again.po" || { echo "build-a2pxe-image: not reproducible" >&2; exit 1; }
rm -f "$B/again.po"
for f in "$ROOT/build/a2boot/stage1.bin" "$B/a2pxe.bin" "$OUT"; do
    printf '  %8d B  %s  %s\n' "$(stat -c %s "$f")" "$(sha256sum "$f" | cut -c1-64)" "$f"
done

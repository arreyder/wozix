#!/usr/bin/env bash
# tests/vfs-gfi/run.sh -- A2-614 (N4): GFI blocks_used = size/512 + 1 with
# the carry into the high byte, under sim65. HOST only, 0 MAME.
set -euo pipefail
D="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$D/../.." && pwd)"
TC="$ROOT/toolchains/.install/cc65/bin"
O="$ROOT/build/tests/vfs-gfi"
mkdir -p "$O"
run() {  # $1 = label, rest = extra ca65 flags
  local lbl=$1; shift
  "$TC/cl65" -t sim65c02 --cpu 65C02 --asm-include-dir "$ROOT/os/maux/vfs/maux" --asm-include-dir "$D" "$@" \
    -o "$O/gfi_$lbl" "$D/gfi_test.s"
  set +e; "$TC/sim65" "$O/gfi_$lbl"; local rc=$?; set -e
  echo "$lbl: rc=$rc"
  return $rc
}
run fixed
if run prefix --asm-define OLD=1; then
  echo "vfs-gfi: FAIL (pre-fix sequence unexpectedly passed)"; exit 1
fi
echo "vfs-gfi: PASS ($(grep -c '^ *\.byte' "$D/cases.inc") cases; pre-fix fails as expected; 0 MAME)"

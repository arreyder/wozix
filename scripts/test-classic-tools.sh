#!/bin/sh
# test-classic-tools.sh -- A2-876: stty, mem/peek/poke, getty, who and w.
# HOST-only: no MAME, no Docker, no serial hardware.
#   1. the tools build for the 6502 and fit under $BE00
#   2. unit tests of the pure headers (host gcc)
#   3. getty + `msh -i` over a pseudo-terminal; stty, who, w on stand-ins
#   4. mem's access routine in a2emu65
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
TOOLS="stty mem peek poke getty who w msh"
LOG="$ROOT/build/reports/classic-tools.log"
OUT="$ROOT/build/classic-tools"
rm -rf "$OUT"
mkdir -p "$OUT"

echo "== classic tools: 65C02 build =="
stage_make_tools $TOOLS >"$LOG" 2>&1 ||
    { echo "test-classic-tools: build failed (see $LOG)"; exit 1; }
for t in $TOOLS; do
    size=$(stat -c %s "build/bin/maux-llvm/$t.bin")
    room=$((0xBE00 - 0x0800 - size))
    printf '  %-6s %6d B  %6d B free\n' "$t" "$size" "$room"
    [ "$room" -ge 0 ] || { echo "test-classic-tools: $t is too big"; exit 1; }
done
cmp -s build/bin/maux-llvm/mem.bin build/bin/maux-llvm/peek.bin &&
    cmp -s build/bin/maux-llvm/mem.bin build/bin/maux-llvm/poke.bin ||
    { echo "test-classic-tools: peek/poke are not mem"; exit 1; }

echo "== classic tools: unit tests =="
gcc -std=gnu99 -Wall -Wextra -Wno-unused-function -Werror -I apps/maux \
    -DUTMP_PATH0="\"$OUT/utmp0\"" -DUTMP_PATH1="\"$OUT/utmp1\"" \
    -o "$OUT/unit" scripts/classic-host/unit_test.c
"$OUT/unit"

echo "== classic tools: getty session, stty, who, w =="
timeout 180 python3 -I -B scripts/classic-host/session_test.py "$ROOT" "$OUT"

echo "== classic tools: mem access in a2emu65 =="
timeout 120 python3 -I -B scripts/check-mem-access.py
echo "test-classic-tools: PASS"

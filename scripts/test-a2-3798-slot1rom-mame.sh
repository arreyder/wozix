#!/usr/bin/env bash
# A2-3798 / gh#50 bounded MAME model smoke: one -nothrottle apple2ee boot of
# emulator/mame/slot1rom-model.lua (read taps only; no card firmware, no
# flashing).  Prints the script's PASS line and exits 0 only on PASS.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT="$ROOT/build/a2-3798-slot1rom-mame"
CNAME="a2-3798-slot1rom-mame"

ROMSRC=""
for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
         "$(dirname "$ROOT")/wozix/roms/mame"; do
    if [ -f "$c/apple2ee/342-0303-a.e8" ]; then
        ROMSRC=$c
        break
    fi
done
if [ -z "$ROMSRC" ]; then
    echo "test-a2-3798-slot1rom-mame: no MAME apple2ee ROM set found" >&2
    exit 1
fi
# emu-run.sh runs the container with ROOT mounted at /work, so stage the
# ROM set under the checkout when the shared copy is outside the worktree.
if [ "$ROMSRC" != "$ROOT/build/roms/mame" ] && \
   [ ! -f "$ROOT/build/roms/mame/apple2ee/342-0303-a.e8" ]; then
    mkdir -p "$ROOT/build/roms/mame"
    cp -a "$ROMSRC"/. "$ROOT/build/roms/mame/"
fi
export MAME_ROMPATH="build/roms/mame"

cleanup() {
    docker rm -f "$CNAME" >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

rm -rf "$OUT"
mkdir -p "$OUT"
scripts/emu-run.sh -d apple2ee -o "$OUT/run" -p stock-nmos \
    -f 600 -t 30 -n "$CNAME" \
    -e A2_HARNESS_EXTRA=emulator/mame/slot1rom-model.lua \
    >"$OUT/emu.log" 2>&1 || {
    echo "test-a2-3798-slot1rom-mame: emu-run failed (see $OUT/emu.log)" >&2
    exit 1
}
line=$(grep -E '^slot1rom-model: (ID=|PASS|FAIL)' "$OUT/run/mame.log" || true)
printf '%s\n' "$line"
if ! printf '%s\n' "$line" | grep -q '^slot1rom-model: PASS$'; then
    echo "test-a2-3798-slot1rom-mame: FAIL (see $OUT/run/mame.log)" >&2
    exit 1
fi
echo "test-a2-3798-slot1rom-mame: PASS (1 bounded MAME boot, 0 flashes)"

#!/usr/bin/env bash
# test-direct-drv.sh [--card IMAGE] -- A2-929: the boot-time micro-drivers
# (/lib/drv/*.drv) and the No-Slot Clock. HOST only (vrEmu6502; no MAME, no
# Docker). SKIPs without the patched release volume or the CPU core.
#   1. the drivers build (os/maux/direct/drv/NAME.s -> NAME.drv)
#   2. nsc.drv on the W65C02 against a DS1216E model (test/drv_test.c)
#   3. the loader and the clock through the boot of a workstation card
#      (check-direct-drv.py). --card uses a card built already; without it one
#      is built, which takes a few minutes the first time.
# test-direct-workstation.sh runs 2 and 3 on the card it builds.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
CARD=
while [ $# -gt 0 ]; do
    case "$1" in
        --card) CARD=$2; shift 2 ;;
        *) echo "usage: $0 [--card IMAGE]" >&2; exit 2 ;;
    esac
done
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
if [ ! -f third_party/src/maux-patched/build/play.po ] ||
   [ ! -f "$VR/vrEmu6502.c" ]; then
    echo "test-direct-drv: SKIP (needs os/maux/build.sh patched and $VR)"
    exit 0
fi
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1
W="$ROOT/build/drv-test"
rm -rf "$W"
mkdir -p "$W"

echo "== drivers =="
scripts/build-direct-drivers.sh "$W/drv"
scripts/build-direct-drivers.sh "$W/again" >/dev/null
cmp "$W/drv/nsc.drv" "$W/again/nsc.drv" ||
    { echo "test-direct-drv: nsc.drv is not reproducible"; exit 1; }
cmp "$W/drv/w5100.drv" "$W/again/w5100.drv" ||
    { echo "test-direct-drv: w5100.drv is not reproducible"; exit 1; }
cmp "$W/drv/cogs.drv" "$W/again/cogs.drv" ||
    { echo "test-direct-drv: cogs.drv is not reproducible"; exit 1; }

echo "== nsc.drv on the W65C02 =="
gcc -std=gnu99 -O2 -Wall -DVR_EMU_6502_STATIC -I "$VR" -o "$W/drv_test" \
    os/maux/direct/test/drv_test.c "$VR/vrEmu6502.c" 2>"$W/drv_test.log" ||
    { cat "$W/drv_test.log"; exit 1; }
"$W/drv_test" "$W/drv/nsc.drv" | tail -4

echo "== w5100.drv on the W65C02 =="
gcc -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-error=maybe-uninitialized \
    -DVR_EMU_6502_STATIC -I "$VR" -o "$W/w5100_test" \
    os/maux/direct/test/w5100_test.c "$VR/vrEmu6502.c" 2>"$W/w5100_test.log"
"$W/w5100_test" "$W/drv/w5100.drv"

echo "== cogs.drv on the W65C02 =="
gcc -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-error=maybe-uninitialized \
    -DVR_EMU_6502_STATIC -I "$VR" -o "$W/cogs_test" \
    os/maux/direct/test/cogs_test.c "$VR/vrEmu6502.c" 2>"$W/cogs_test.log"
"$W/cogs_test" "$W/drv/cogs.drv"

echo "== the loader and the clock, through the boot =="
if [ -z "$CARD" ]; then
    CARD="$W/ws.hdv"
    scripts/build-direct-workstation-image.sh --out "$CARD" >"$W/build.log" 2>&1 ||
        { tail -30 "$W/build.log"; exit 1; }
fi
cmp "$W/drv/nsc.drv" <(build/tools/a2minix cat "$CARD" /lib/drv/nsc.drv) ||
    { echo "test-direct-drv: the card's /lib/drv/nsc.drv is not the one built"; exit 1; }
cmp "$W/drv/w5100.drv" <(build/tools/a2minix cat "$CARD" /lib/drv/w5100.drv) ||
    { echo "test-direct-drv: the card's /lib/drv/w5100.drv is not the one built"; exit 1; }
cmp "$W/drv/cogs.drv" <(build/tools/a2minix cat "$CARD" /lib/drv/cogs.drv) ||
    { echo "test-direct-drv: the card's /lib/drv/cogs.drv is not the one built"; exit 1; }
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
    os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" 2>"$W/sim.log" ||
    { cat "$W/sim.log"; exit 1; }
"$ROOT/toolchains/.install/llvm-mos-repaired/bin/mos-common-clang" \
    -mcpu=mos65c02 -nostdlib -T os/maux/direct/test/sp.ld -o "$W/sp.bin" \
    os/maux/direct/test/sp.S
timeout 600 python3 -I -B scripts/check-w5100-boot.py "$W/sim" "$W/sp.bin" "$W" "$CARD" "$ROOT"
timeout 900 python3 -I -B scripts/check-cogs-boot.py "$W/sim" "$W/sp.bin" "$W/cogs" "$CARD" "$ROOT"
cp "$CARD" "$W/nsc-only.hdv"
build/tools/a2minix rm "$W/nsc-only.hdv" /lib/drv/w5100.drv
build/tools/a2minix rm "$W/nsc-only.hdv" /lib/drv/cogs.drv
timeout 1800 python3 -I -B scripts/check-direct-drv.py "$W/sim" "$W/sp.bin" \
    "$W/boot" "$W/nsc-only.hdv" "$ROOT"
echo "test-direct-drv: PASS"

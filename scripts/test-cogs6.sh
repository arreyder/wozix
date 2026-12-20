#!/usr/bin/env bash
# test-cogs6.sh -- A2-2368: the Slot-6 guest shim (os/maux/a2pxe/cogs6.c) as the real
# cogs6.bin payload on a W65C02 with a model of the A2CoGS card (test/cogs6_test.c), plus
# the A2BENCH 1.2 screen gates on the resident part bench.c now probes from. HOST only:
# no MAME, no Docker, no device.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
W="$ROOT/build/cogs6-test"
rm -rf "$W"
mkdir -p "$W"

echo "== cogs6: payload + resident bench, built from scratch =="
make -s -j"$(stage_jobs)" "$ROOT/build/a2pxe/cogs6.bin" "$ROOT/build/a2pxe/a2bench.bin" >"$W/build.log" 2>&1 ||
    { cat "$W/build.log"; exit 1; }
echo "  cogs6.bin $(stat -c %s "$ROOT/build/a2pxe/cogs6.bin") B at \$4000, a2bench.res $(stat -c %s "$ROOT/build/a2pxe/a2bench.res") B at \$8000"

gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/cogs6_test" \
    os/maux/a2pxe/test/cogs6_test.c "$VR/vrEmu6502.c" 2>"$W/gcc.log" ||
    { cat "$W/gcc.log"; exit 1; }

if [ ! -x "$ROOT/tools/a2emu65" ]; then
    echo "== cogs6: build in-repo a2emu65 for the screen gates =="
    make -s -j"$(stage_jobs)" -C "$ROOT/tools" a2emu65 >"$W/a2emu65.log" 2>&1 ||
        { cat "$W/a2emu65.log"; exit 1; }
fi
export A2EMU65="$ROOT/tools/a2emu65"

echo "== cogs6: good card (probe, resync, PING, CONNECT, SEND, DATA skip, PONG/INFO) =="
timeout 120 "$W/cogs6_test" "$ROOT/build/a2pxe/cogs6.bin"
echo "== cogs6: absent card (\$FF bus) writes nothing =="
timeout 120 "$W/cogs6_test" "$ROOT/build/a2pxe/cogs6.bin" --absent
echo "== cogs6: a W5100 in slot 6 is refused by the probe =="
timeout 120 "$W/cogs6_test" "$ROOT/build/a2pxe/cogs6.bin" --w5100

echo "== cogs6: A2BENCH 1.2 screen init still holds with the probe in == "
python3 -I -B "$ROOT/scripts/check-a2bench12-screenemu.py"
python3 -I -B "$ROOT/scripts/check-a2bench12-realinit.py"

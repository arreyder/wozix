#!/usr/bin/env bash
# test-a2flash.sh -- A2-958: a2flash.bin, the SmartPort flasher over the Uthernet II, and
# tools/a2flash.py, its host side. HOST only: no MAME, no Docker, no device, nothing but 127.0.0.1.
#
#   1. a2flash.bin twice from scratch, bit for bit the same
#   2. os/maux/a2flash/test/a2flash_test.c: the payload on a W65C02 with a model W5100 (socket 1)
#      and SmartPort: damaged, repeated and reordered data, refusals, errors, cycle counts
#      scripts/test-a2flash.py: the host tool against a scripted Apple
#      scripts/test-a2flash-fast.py (A2-2037): pipelined windows and --no-crc, byte-identical
#      images, loss recovery, the window fallback, and a measured round-trip cut
#      tools/test-a2cogs_slot6.py (A2-2201): Slot-6 CoGS/W5500 design host tests and --cogs TCP mode
#   3. scripts/check-a2flash.py: a2pxe.po, a2bench.bin, a2flash.py --launch, to the sim's unit 2
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
W="$ROOT/build/a2flash-test"
rm -rf "$W"
mkdir -p "$W"

echo "== a2flash: a2flash.bin, built twice from scratch =="
sums=()
for i in 1 2; do
    scripts/build-a2flash.sh "$W/build-$i" >"$W/build-$i.log" 2>&1 || { cat "$W/build-$i.log"; exit 1; }
    sums+=("$(sha256sum "$W/build-$i/a2flash.bin" | cut -c1-64)")
done
[[ ${sums[0]} == "${sums[1]}" ]] || { echo "test-a2flash: a2flash.bin is not reproducible"; exit 1; }
mkdir -p build/a2flash
cp "$W/build-1/a2flash.bin" "$W/build-1/a2flash.map" "$W/build-1/a2flash.lbl" build/a2flash/
echo "  built twice: $(stat -c %s build/a2flash/a2flash.bin) B, SHA-256 ${sums[0]}"

echo "== a2flash: the payload on the model W5100 and SmartPort =="
CFLAGS=(-std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR")
cc "${CFLAGS[@]}" -Wall -Wextra -Wno-maybe-uninitialized -o "$W/a2flash_test" os/maux/a2flash/test/a2flash_test.c "$VR/vrEmu6502.c"
"$W/a2flash_test" build/a2flash/a2flash.bin
python3 -I -B scripts/test-a2flash.py
python3 -I -B scripts/test-a2flash-fast.py
python3 -I -B tools/test-a2cogs_slot6.py

echo "== a2flash: a2pxe -> a2bench -> a2flash -> the SmartPort card's unit 2 =="
cc "${CFLAGS[@]}" -o "$W/sim" os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c"
make -s -j"$(stage_jobs)" "$ROOT/build/a2pxe/a2bench.bin" >"$W/a2bench-build.log" 2>&1 ||
    { cat "$W/a2bench-build.log"; exit 1; }
scripts/build-a2pxe-image.sh --out "$W/a2pxe.po" >"$W/a2pxe-build.log" 2>&1 || { cat "$W/a2pxe-build.log"; exit 1; }
scripts/build-a2boot-image.sh >"$W/a2boot-build.log" 2>&1 || { cat "$W/a2boot-build.log"; exit 1; }
python3 -I -B scripts/check-a2flash.py "$W/sim" "$W/e2e" "$W/a2pxe.po" "$ROOT"
echo "test-a2flash: PASS"

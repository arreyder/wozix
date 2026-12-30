#!/usr/bin/env bash
# test-a2nbd.sh -- A2-938: a2nbd.bin, the block-device payload for a2pxe.po, and the server's
# --blockdev. HOST only: the 65C02 runs in the CPU harness (os/maux/a2boot/test/sim.c) with a
# model of the Uthernet II's W5100 whose UDP socket is a real one on the loopback, to the real
# tools/a2pxed.py. No MAME, no Docker, no network beyond 127.0.0.1.
#
#   1. a2nbd.bin twice from scratch, bit for bit the same
#   2. the volumes it boots from (a2pxe.po, a2boot's Phase-A volume)
#   3. scripts/check-a2nbd.py: a2pxe.po fetches it, it boots a2boot volumes over UDP
#      (tools/a2pxed.py's own tests of --blockdev are in scripts/test-a2pxed.py, run by
#      test-a2pxe.sh)
set -euo pipefail
unset A2_APPLE_IP A2_GATEWAY_IP A2_PXE_SERVER A2_PXE_MAC
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
W="$ROOT/build/a2nbd-test"
rm -rf "$W"
mkdir -p "$W"

echo "== a2nbd: a2nbd.bin, built twice from scratch =="
sums=()
for i in 1 2; do
    rm -f "$ROOT/build/a2pxe/a2nbd.bin" "$ROOT/build/a2pxe/a2nbd.map"
    make -s -j"$(stage_jobs)" "$ROOT/build/a2pxe/a2nbd.bin" >"$W/build-$i.log" 2>&1 ||
        { cat "$W/build-$i.log"; exit 1; }
    sums+=("$(sha256sum "$ROOT/build/a2pxe/a2nbd.bin" | cut -c1-64)")
done
[[ ${sums[0]} == "${sums[1]}" ]] || { echo "test-a2nbd: a2nbd.bin is not reproducible"; exit 1; }
size=$(stat -c %s "$ROOT/build/a2pxe/a2nbd.bin")
echo "  built twice: $size B, SHA-256 ${sums[0]}"
echo "  at \$4000-\$$(printf '%04X' $((0x4000 + size - 1))), a2pxed's default load address, window to \$BEFF"

echo "== a2nbd: the volumes =="
scripts/build-a2pxe-image.sh --out "$W/a2pxe.po" >"$W/a2pxe-build.log"
cp "$W/a2pxe.po" "$ROOT/build/disks/a2pxe.po"
echo "  a2pxe.po $(sha256sum "$W/a2pxe.po" | cut -c1-64) (the loader is unchanged by a2nbd)"
scripts/build-a2boot-image.sh >"$W/a2boot-build.log"

echo "== a2nbd: booted by a2pxe.po, served by a2pxed (--blockdev) =="
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
    os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" 2>"$W/sim.log" ||
    { cat "$W/sim.log"; exit 1; }
timeout 3000 python3 -I -B scripts/check-a2nbd.py "$W/sim" "$W/check" "$ROOT/build/disks/a2pxe.po" "$ROOT"
echo "test-a2nbd: PASS"

#!/usr/bin/env bash
# test-a2pxe.sh -- A2-935: the network boot loader (a2pxe.po) and its server (tools/a2pxed.py).
# HOST only: the 65C02 runs in the CPU harness (os/maux/a2boot/test/sim.c) with a model of the
# Uthernet II's W5100 whose UDP socket is a real one on the loopback, to the real server. No
# MAME, no Docker, no network beyond 127.0.0.1.
#
#   1. the protocol core in C (os/maux/a2pxe/host_test.c)
#   2. a2pxe.po twice from scratch, bit for bit the same (143,360 bytes)
#   3. the server (scripts/test-a2pxed.py), against the C core and on a real socket
#   4. the loader booted from slot 5 against the server (scripts/check-a2pxe.py)
set -euo pipefail
unset A2_APPLE_IP A2_GATEWAY_IP A2_PXE_SERVER A2_PXE_MAC
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
W="$ROOT/build/a2pxe-test"
rm -rf "$W"
mkdir -p "$W"

echo "== a2pxe: protocol core (os/maux/a2pxe/host_test.c) =="
gcc -std=c99 -Wall -Wextra -Werror -O1 -D_POSIX_C_SOURCE=200809L -I os/maux/a2pxe \
    os/maux/a2pxe/host_test.c -o "$W/a2pxe_host_test"
"$W/a2pxe_host_test" | grep -v '^VEC'

echo "== a2pxe: a2pxe.po, built twice from scratch =="
sums=()
for i in 1 2; do
    rm -f "$ROOT/build/a2pxe/a2pxe.bin" "$ROOT/build/a2boot/stage1.bin"
    scripts/build-a2pxe-image.sh --out "$W/a2pxe-$i.po" >"$W/build-$i.log"
    sums+=("$(sha256sum "$W/a2pxe-$i.po" | cut -c1-64)")
done
cmp "$W/a2pxe-1.po" "$W/a2pxe-2.po" || { echo "test-a2pxe: a2pxe.po is not reproducible"; exit 1; }
size=$(stat -c %s "$W/a2pxe-1.po")
[[ $size -eq 143360 ]] || { echo "test-a2pxe: a2pxe.po is $size bytes, not 143360"; exit 1; }
echo "  built twice: $size B, SHA-256 ${sums[0]}"
echo "  loader $(stat -c %s "$ROOT/build/a2pxe/a2pxe.bin") of 8192 B (stage 1 reads 16 sectors)"
cp "$W/a2pxe-1.po" "$ROOT/build/disks/a2pxe.po"

echo "== a2pxe: tools/a2pxed.py and the image builder =="
python3 -I -B scripts/test-a2pxed.py "$W/a2pxe_host_test"

echo "== a2pxe: the loader booted from slot 5, served by a2pxed =="
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
    os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" 2>"$W/sim.log" ||
    { cat "$W/sim.log"; exit 1; }
timeout 1800 python3 -I -B scripts/check-a2pxe.py "$W/sim" "$W/check" "$ROOT/build/disks/a2pxe.po" "$ROOT"
echo "test-a2pxe: PASS"

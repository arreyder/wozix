#!/usr/bin/env bash
# test-a2bench.sh -- A2-944: a2bench.bin, the lights-out resident control payload for a2pxe.po, and
# tools/a2benchctl.py, its host side. HOST only: the 65C02 runs in the CPU harness (sim.c) with a
# model of the Uthernet II's W5100 whose UDP socket is a real one on the loopback, and a Super
# Serial Card whose far end is a pseudo-terminal; a2pxed.py and a2benchctl.py are the real tools.
# No MAME, no Docker, no device but a pty, nothing but 127.0.0.1.
#
#   1. a2bench.bin twice from scratch, bit for bit the same; a2pxe.po unchanged
#   2. test/ssc_burst_test.c: unpaced serial frames against a 6551 that holds one byte
#      scripts/test-a2benchctl.py: the host tool against a model of the protocol
#   3. scripts/check-a2bench.py: a2pxe.po fetches a2bench.bin, and a2benchctl drives it
set -euo pipefail
unset A2_APPLE_IP A2_GATEWAY_IP A2_PXE_SERVER A2_PXE_MAC
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
W="$ROOT/build/a2bench-test"
A2PXE_PO_SHA256=4454d6bdedbe6937312537e6c143c5bbeff9aeb681d2981f22a17743dd233710   # pin-ok: deterministic 140 KiB a2pxe.po with neutral RFC 5737 defaults (UP-3 / A2-4362)
rm -rf "$W"
mkdir -p "$W"

echo "== a2bench: a2bench.bin, built twice from scratch =="
sums=()
for i in 1 2; do
    rm -f "$ROOT/build/a2pxe/a2bench.bin" "$ROOT/build/a2pxe/a2bench.res" "$ROOT/build/a2pxe/a2bench.map"
    make -s -j"$(stage_jobs)" "$ROOT/build/a2pxe/a2bench.bin" >"$W/build-$i.log" 2>&1 ||
        { cat "$W/build-$i.log"; exit 1; }
    sums+=("$(sha256sum "$ROOT/build/a2pxe/a2bench.bin" | cut -c1-64)")
done
[[ ${sums[0]} == "${sums[1]}" ]] || { echo "test-a2bench: a2bench.bin is not reproducible"; exit 1; }
echo "  built twice: $(stat -c %s "$ROOT/build/a2pxe/a2bench.bin") B, SHA-256 ${sums[0]}"
echo "  resident part $(stat -c %s "$ROOT/build/a2pxe/a2bench.res") B at \$8000"
echo "== a2bench: A2BENCH 1.2 screen init (A2-2018/A2-2050) =="
python3 -I -B "$ROOT/scripts/check-a2bench12-screenemu.py"
python3 -I -B "$ROOT/scripts/check-a2bench12-realinit.py"
scripts/build-a2pxe-image.sh --out "$W/a2pxe.po" >"$W/a2pxe-build.log"
got=$(sha256sum "$W/a2pxe.po" | cut -c1-64)
[[ $got == "$A2PXE_PO_SHA256" ]] || { echo "test-a2bench: a2pxe.po changed: $got"; exit 1; }
mkdir -p "$ROOT/build/disks"
cp "$W/a2pxe.po" "$ROOT/build/disks/a2pxe.po"
echo "  a2pxe.po unchanged: $got"

make -s -j"$(stage_jobs)" "$ROOT/build/a2pxe/a2nbd.bin"       # a2bench chains into it (the real one)
scripts/build-a2boot-image.sh >"$W/a2boot-build.log"            # a2boot's stage 2 and kernels, and a2minix

echo "== a2bench: unpaced 9,600-baud frames against a one-byte 6551 (A2-958, A2-1301) =="
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/ssc_burst" \
    os/maux/a2pxe/test/ssc_burst_test.c "$VR/vrEmu6502.c" 2>"$W/ssc_burst.log" ||
    { cat "$W/ssc_burst.log"; exit 1; }
timeout 900 "$W/ssc_burst" "$ROOT/build/a2pxe/a2bench.bin"

echo "== a2bench: tools/a2benchctl.py against a model of the protocol =="
python3 -I -B -W error::ResourceWarning scripts/test-a2benchctl.py 2>&1 | tail -4

echo "== a2bench: a2pxe.po -> a2bench.bin, driven by a2benchctl over UDP and a serial line =="
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
    os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" 2>"$W/sim.log" ||
    { cat "$W/sim.log"; exit 1; }
timeout 3000 python3 -I -B scripts/check-a2bench.py "$W/sim" "$W/check" "$ROOT/build/disks/a2pxe.po" "$ROOT"
echo "test-a2bench: PASS"

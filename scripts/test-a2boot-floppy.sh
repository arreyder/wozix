#!/usr/bin/env bash
# test-a2boot-floppy.sh -- A2-932: a2boot's Disk II floppy bootstrap. HOST only
# (vrEmu6502 and a model of the Disk II; no MAME, no Docker, no hardware).
#   1. the floppy builds, twice, to the same bytes; boot0 fits 256 B, boot1 512 B,
#      stage 2 8 KiB; nothing but NMOS 6502 opcodes in either
#   2. the nibbles scripts/a2floppy.py makes are CiderPress II's, byte for byte
#   3. the boot, in the CPU harness: the load, every sector right the first time,
#      the seek, the retries, the sectors that are not there, the handoff
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1
W="$ROOT/build/a2boot-floppy-test"
rm -rf "$W"
mkdir -p "$W"

echo "== floppy: build =="
scripts/build-a2boot-floppy.sh --out "$W/floppy.dsk" | tee "$W/build.log"
F="$ROOT/build/a2boot-floppy/one"
[ "$(stat -c %s "$W/floppy.dsk")" = 143360 ] || { echo "test-a2boot-floppy: not 140 KB"; exit 1; }
[ "$(stat -c %s "$F/boot0.bin")" = 256 ] && [ "$(stat -c %s "$F/boot1.bin")" = 512 ] ||
    { echo "test-a2boot-floppy: boot0 or boot1 is the wrong size"; exit 1; }
s2=$(stat -c %s "$ROOT/build/a2boot/stage2.bin")
[ "$s2" -le 8192 ] || { echo "test-a2boot-floppy: stage 2 is $s2 B, over 8,192"; exit 1; }
echo "  stage 2: $s2 of 8192 B"
# boot0 and boot1 are assembled with ca65 --cpu 6502, which refuses a 65C02 opcode (the
# check that it does: stz must not assemble), so a 6502 gets as far as stage 2's message
printf '        .setcpu "6502"\n        stz $30\n' >"$W/c02.s"
if "$ROOT/toolchains/.install/cc65/bin/ca65" --cpu 6502 -o "$W/c02.o" "$W/c02.s" 2>/dev/null; then
    echo "test-a2boot-floppy: ca65 --cpu 6502 took a 65C02 opcode"; exit 1
fi
echo "  boot0 and boot1: NMOS 6502 only (ca65 --cpu 6502 refuses the rest)"

echo "== floppy: nibbles against CiderPress II =="
if command -v cp2 >/dev/null; then
    cp2 create-disk-image "$W/cp2.nib" 140k dos >/dev/null 2>&1
    cp2 copy-sectors "$W/floppy.dsk" "$W/cp2.nib" | tail -1
    cmp "$W/cp2.nib" "$W/floppy.nib" ||
        { echo "test-a2boot-floppy: our nibbles are not CiderPress II's"; exit 1; }
    echo "  35 tracks x 6,656 nibbles identical"
else
    echo "  cp2 not on PATH: SKIP"
fi

echo "== floppy: boot =="
if [ ! -f "$VR/vrEmu6502.c" ]; then
    echo "a2boot floppy boot: SKIP (no vrEmu6502 at $VR)"
else
    gcc -std=gnu99 -O2 -Wall -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
        os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" 2>"$W/sim.log" ||
        { cat "$W/sim.log"; exit 1; }
    timeout 1200 python3 -I -B scripts/check-a2boot-floppy.py "$W/sim" "$W/cases" "$ROOT"
fi
echo "test-a2boot-floppy: PASS"

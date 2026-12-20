#!/usr/bin/env bash
# test-a2boot.sh -- A2-878: Direct Minix Boot, Phase A. HOST only.
#   1. build both stages and the volume (fsck'd, and the same twice)
#   2. size limits and the NMOS instruction set
#   3. the core (options, Minix reader, loader) on the host
#   4. block 0 -> stage 2 -> stub kernel in a2emu65
#   5. menu, options and failure paths in the typing harness
set -euo pipefail
ulimit -c 0  # RLIMIT_CORE=0 (A2-2322): no core dumps from mandatory host gates
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
B="$ROOT/build/a2boot"
W="$ROOT/build/a2boot-test"
L="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
rm -rf "$W"
mkdir -p "$W"

echo "== a2boot: build =="
scripts/build-a2boot-image.sh --out "$W/full.hdv" >"$W/build.log" 2>&1 ||
    { cat "$W/build.log"; exit 1; }
scripts/build-a2boot-image.sh --out "$W/again.hdv" >>"$W/build.log" 2>&1
cmp "$W/full.hdv" "$W/again.hdv" || { echo "test-a2boot: volume not reproducible"; exit 1; }
# P6.10: the stock-128K image (literal, main + LC bank 1 only) and a volume
# that carries it, for the one-bank default selection.
python3 -I -B scripts/a2boot_image.py kernel --out "$B/w128.a2k" --entry 0x2000 \
    "main:0x2000:$B/stub-woz.main" "lcb1:0xD000:$B/lc1.seg" >>"$W/build.log"
python3 -I -B scripts/a2boot_image.py build --a2minix "$ROOT/build/tools/a2minix" \
    --stage1 "$B/stage1.bin" --stage2 "$B/stage2.bin" --out "$W/w128.hdv" \
    --kernel "$B/stub.a2k" --old "$B/stub-old.a2k" --wozix128 "$B/w128.a2k" \
    >>"$W/build.log"

echo "== a2boot: sizes and instruction set =="
s1=$(stat -c %s "$B/stage1.bin")
s2=$(stat -c %s "$B/stage2.bin")
echo "  stage 1 $s1 B (<= 512), stage 2 $s2 B (<= 8704)"
[ "$s1" -le 512 ] && [ "$s2" -le 8704 ] || { echo "test-a2boot: too big"; exit 1; }
# disassembled as a 6502, a 65C02 opcode reads as unknown. Stage 1: its code
# ends at msgs; the one unknown is the inline ReadBlock parameters. Stage 2:
# the one unknown is the CPU probe's $1A (INC A).
msgs=0x$("$L/llvm-nm" "$B/stage1.bin.elf" | awk '/ msgs$/{print $1}')
u1=$("$L/llvm-objdump" -d --mcpu=mos6502 --stop-address="$msgs" "$B/stage1.bin.elf" | grep -c '<unknown>' || true)
inline=0x$("$L/llvm-nm" "$B/stage2.bin.elf" | awk '/ sp_inline$/{print $1}')
u2=$("$L/llvm-objdump" -d --mcpu=mos6502 --start-address=0x0c04 -j .text "$B/stage2.bin.elf" |
    python3 -c 'import re,sys
start=int(sys.argv[1],16)
print(sum(1 for line in sys.stdin if "<unknown>" in line and
          (lambda m: not m or not start <= int(m.group(1),16) < start+3)(re.match(r"\s*([0-9a-f]+):",line))))' "$inline")
[ "$u1" = 1 ] && [ "$u2" = 1 ] ||
    { echo "test-a2boot: 65C02 opcodes in the loader (unknown: $u1, $u2)"; exit 1; }
echo "  NMOS only"

echo "== a2boot: core =="
gcc -std=gnu99 -Wall -Wextra -Werror -DA2BOOT_HOST -I os/maux/a2boot \
    -o "$W/host_test" os/maux/a2boot/host_test.c os/maux/a2boot/core.c
"$W/host_test" "$W/full.hdv" "$B/stub.a2k" "$B/stub-old.a2k" "$W/w128.hdv"

echo "== a2boot: block 0 to the stub in a2emu65 =="
timeout 600 python3 -I -B scripts/check-a2boot-emu.py "$W/full.hdv"
python3 -I scripts/check-a2boot-disk2.py

echo "== a2boot: menu and failure paths =="
. "$ROOT/scripts/lib/skip-guard.sh"
if [ ! -f "$VR/vrEmu6502.c" ]; then
    note_skip "a2boot menu: no vrEmu6502 at $VR"
else
    gcc -std=gnu99 -O2 -Wall -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
        os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c"
    "$L/mos-common-clang" -mcpu=mos65c02 -nostdlib -T os/maux/a2boot/test/fakesp.ld \
        -o "$W/fakesp.bin" os/maux/a2boot/test/fakesp.S
    image() { # name, then a2boot_image.py build arguments
        local name=$1; shift
        python3 -I -B scripts/a2boot_image.py build \
            --a2minix "$ROOT/build/tools/a2minix" --stage1 "$B/stage1.bin" \
            --stage2 "$B/stage2.bin" --out "$W/$name" "$@" >>"$W/build.log"
    }
    image cmdline.hdv --kernel "$B/stub.a2k" --cmdline "cols=40 quiet console=serial baud=300"
    image optout.hdv --kernel "$B/stub.a2k" --cmdline "timer=off nodrv=mouse,ssc"
    image noold.hdv --kernel "$B/stub.a2k"
    { printf 'XXXX'; tail -c +5 "$B/stub.a2k"; } > "$W/bad.a2k"
    image badk.hdv --kernel "$W/bad.a2k"
    image small.hdv --kernel "$B/stub.a2k" --zones 192
    python3 -I - "$W" "$B" <<'PY'
import sys
w, b = sys.argv[1:]
open(w + '/low.seg', 'wb').write(bytes((i * 11 + 5) & 255 for i in range(0x1800)))
open(w + '/high.seg', 'wb').write(bytes((i * 13 + 9) & 255 for i in range(0x6F00)))
open(w + '/stub.seg', 'wb').write(open(b + '/stub.main', 'rb').read())
PY
    python3 -I -B scripts/a2boot_image.py kernel --out "$W/low.a2k" --entry 0x2000 \
        "main:0x0800:$W/low.seg" "main:0x2000:$W/stub.seg" "main:0x5000:$W/high.seg"
    image low.hdv --kernel "$W/low.a2k"
    timeout 900 python3 -I -B scripts/check-a2boot-menu.py "$W/sim" "$W/fakesp.bin" "$W"
    # A2-1341: the typing harness queues keys until a $C000 read, so it
    # cannot model the A2Pico2's stale latch.  --stale sets the $C000 high
    # bit at a screen marker and leaves the strobe set, as that menu key is.
    # The $C010 pre-clear before countdown() must drop it; a key pressed
    # after the pre-clear must still open the menu.
    head -c 512 "$W/full.hdv" > "$W/full.boot"
    "$W/sim" "$W/full.boot" "$W/fakesp.bin" "$W/full.hdv" \
        --stale 'memtest' x --until 'MAUX STUB RUNNING' --max 16000000 \
        >"$W/stale.log" 2>&1
    grep -q 'MAUX STUB RUNNING' "$W/stale.log" &&
        ! grep -q 'o options' "$W/stale.log" ||
        { echo "test-a2boot: a stale key trapped the boot in the menu"; exit 1; }
    "$W/sim" "$W/full.boot" "$W/fakesp.bin" "$W/full.hdv" \
        --on 'booting 1 in 3 s' x --until 'o options' --max 16000000 \
        >"$W/fresh.log" 2>&1
    grep -q 'o options' "$W/fresh.log" &&
        ! grep -q 'MAUX STUB RUNNING' "$W/fresh.log" ||
        { echo "test-a2boot: a fresh key did not open the menu"; exit 1; }
    echo '  stale $C010 key boots through; a fresh key opens the menu'
fi
fail_if_skipped "test-a2boot"
echo "test-a2boot: PASS"

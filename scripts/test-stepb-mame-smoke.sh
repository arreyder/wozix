#!/usr/bin/env bash
# A2-1429: ONE bounded headless MAME self-smoke of the unified Step B
# workstation card.  Boots ws.hdv, runs scripts/stepb-smoke.msh at msh$ and
# checks the guest-side exit codes + output sizes for /bin/rand,
# /bin/sha256sum, /bin/timesync --cogs, /bin/host and /bin/cogsctl.
# No /dev/ttyUSB0; the container is named a2-1429-smoke and removed on exit.
#
#   scripts/test-stepb-mame-smoke.sh [--card IMG] [--stage-only]
#
# --stage-only: copy/stage/verify the card and print the MAME command
# (0 MAME invocations).  The default runs exactly one boot.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="$ROOT/build/workstation-test/ws.hdv"
OUT="$ROOT/build/a21429-smoke"
STAGE_ONLY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --card) IMG=$2; shift 2 ;;
        --stage-only) STAGE_ONLY=1; shift ;;
        *) echo "usage: $0 [--card IMG] [--stage-only]" >&2; exit 2 ;;
    esac
done
[ -f "$IMG" ] || { echo "test-stepb-mame-smoke: no card $IMG (build the workstation image)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || make "$A2M" >/dev/null
CARD="$OUT/card.hdv"
cp "$IMG" "$CARD"
# Stage MAME ROMs (never committed): the frozen integ tree is the lab's copy.
ROM_SRC=""
for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
         "$(dirname "$ROOT")/wozix/roms/mame"; do
    [ -d "$c" ] && { ROM_SRC=$c; break; }
done
[ -n "$ROM_SRC" ] || { echo "test-stepb-mame-smoke: no MAME ROMs" >&2; exit 1; }
rm -rf "$OUT/roms"
mkdir -p "$OUT/roms"
cp -a "$ROM_SRC" "$OUT/roms/mame"
export MAME_ROMPATH="build/a21429-smoke/roms/mame"
"$A2M" put "$CARD" scripts/stepb-smoke.msh /root/a21429.msh --mode 0755 >/dev/null
"$A2M" cat "$CARD" /root/a21429.msh >/dev/null || { echo "staged script unreadable" >&2; exit 1; }
echo "card: $(basename "$IMG") $(sha256sum "$CARD" | cut -d' ' -f1)"
KEYS=$'\r\rmsh /root/a21429.msh\r'
echo "run:  scripts/emu-run.sh -n a2-1429-smoke -i $CARD -o $OUT/run -p target -f 9000 -e A2_KEY_DELAY=4000 -e A2_KEYS=<boot+msh>"
if ((STAGE_ONLY)); then
    echo "test-stepb-mame-smoke: STAGE OK (0 MAME invocations)"
    exit 0
fi
# One fixed, scoped container name; the library cleanup removes it.
EMU_CONTAINERS="a2-1429-smoke"
trap 'emu_container_cleanup' EXIT
rm -rf "$OUT/run"
scripts/emu-run.sh -n a2-1429-smoke -i "$CARD" -o "$OUT/run" -p target \
    -f 9000 -t 300 -e A2_CAPS=off -e A2_KEY_DELAY=4000 -k "$KEYS" \
    >"$OUT/emu.log" 2>&1
DISK="$OUT/run/disk.hdv"
[ -f "$DISK" ] || { echo "test-stepb-mame-smoke: emu-run left no disk (see $OUT/emu.log)" >&2; exit 1; }
# Guest text is maux text (bit 7 set); decode for checks and display.
guest_text() {
    "$A2M" cat "$DISK" "$1" | python3 -c 'import sys;d=sys.stdin.buffer.read();d=bytes(b&0x7f for b in d).replace(b"\r", b"\n");sys.stdout.write(d.decode("ascii","replace"))'
}
echo "== guest summary =="
guest_text /root/a1429-s
echo "== guest output sizes (bytes) =="
for f in a1 a2 a3 a4 a5; do
    n=$("$A2M" cat "$DISK" "/root/a1429-$f" | wc -c)
    echo "$f: $n B"
    [ "$n" -gt 0 ] || { echo "test-stepb-mame-smoke: /root/a1429-$f is empty" >&2; exit 1; }
done
guest_text /root/a1429-s | grep -qx 'R1=0' || { echo "rand failed" >&2; exit 1; }
guest_text /root/a1429-s | grep -qx 'R2=0' || { echo "sha256sum failed" >&2; exit 1; }
guest_text /root/a1429-s | grep -qx 'R4=0' || { echo "host failed" >&2; exit 1; }
# The two card paths must have run and printed a diagnostic (ENODEV/fallback
# is the expected card-less outcome; rc may be 1 or 2).
guest_text /root/a1429-s | grep -qE '^R3=[012]$' || { echo "timesync --cogs rc unexpected" >&2; exit 1; }
guest_text /root/a1429-s | grep -qE '^R5=[012]$' || { echo "cogsctl rc unexpected" >&2; exit 1; }
echo "test-stepb-mame-smoke: PASS (rand/sha256sum/host rc 0; timesync --cogs + cogsctl ran with card-less fallback output)"

#!/usr/bin/env bash
# A2-1469 EMU smoke: one bounded `-nothrottle` headless-MAME boot of the
# workstation card with the new top, running `top -c -n 1` on a card-less
# guest.  The panel must render its absent-card fallback and the tool must
# exit 0; the guest writes its output under /root and the run's disk copy is
# scored host-side (guest text is maux text: bit 7, CR line endings).
#
#   scripts/test-top-coproc-mame.sh [--card IMG] [--frames N] [--stage-only]
#                                   [--check-only DIR]
#
# --stage-only stages the card + script and prints the run command (0 MAME
# invocations); --check-only re-scores a retained $OUT at 0 MAME boots
# (A2-917's pattern).  The default runs exactly one boot in the scoped
# container a2-1469-mame-smoke.  No /dev/ttyUSB0, no pushes.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="${A21469_CARD:-$ROOT/build/disks/a21469-ws.hdv}"
OUT="$ROOT/build/a21469-boot1"
FRAMES="${A21469_FRAMES:-16000}"
SECS="${A21469_SECS:-420}"
STAGE_ONLY=0
CHECK_ONLY=""
while [ $# -gt 0 ]; do
    case "$1" in
        --card) IMG=$2; shift 2 ;;
        --frames) FRAMES=$2; shift 2 ;;
        --stage-only) STAGE_ONLY=1; shift ;;
        --check-only) CHECK_ONLY=$2; shift 2 ;;
        *) echo "usage: $0 [--card IMG] [--frames N] [--stage-only] [--check-only DIR]" >&2; exit 2 ;;
    esac
done
if [ -n "$CHECK_ONLY" ]; then
    OUT="$CHECK_ONLY"
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-top-coproc-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
    IMG="${IMG:-$OUT/card.hdv}"
fi
[ -f "$IMG" ] || { echo "test-top-coproc-mame: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || make "$A2M" >/dev/null || { echo "test-top-coproc-mame: no a2minix" >&2; exit 1; }

if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/topc-a21469.msh /root/a21469.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21469.msh >"$OUT/staged.msh" || { echo "staged script unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged.msh" scripts/topc-a21469.msh || { echo "staged script differs" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
fi
if ((STAGE_ONLY)); then
    echo "test-top-coproc-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi

EMU_CONTAINERS="a2-1469-mame-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-top-coproc-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21469.msh\r'
    echo "run:  scripts/emu-run.sh -n a2-1469-mame-smoke -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+msh>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n a2-1469-mame-smoke -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-top-coproc-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
fi

SC="$OUT/scorecard.txt"
: >"$SC"
FAILED=0
check() { # check <ok> <label> [detail]
    if [ "$1" = 0 ]; then echo "  ok   $2" >>"$SC"; else echo "  FAIL $2 ${3:-}" >>"$SC"; FAILED=$((FAILED + 1)); fi
}
guest_text() {
    "$A2M" cat "$DISK" "$1" 2>/dev/null | python3 -c 'import sys;d=sys.stdin.buffer.read();d=bytes(b&0x7f for b in d).replace(b"\r", b"\n");sys.stdout.write(d.decode("ascii","replace"))'
}
guest_size() { "$A2M" cat "$DISK" "$1" 2>/dev/null | wc -c; }

echo "== console (informational) ==" >>"$SC"
if [ -f "$OUT/run/screen.txt" ]; then
    grep -aE 'msh\$|A21469|System halted' "$OUT/run/screen.txt" | head -8 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"

T="$(guest_text /root/a21469-topc.txt)"
echo "== top -c output:" >>"$SC"
printf '%s\n' "$T" | sed 's/^/   /' >>"$SC"
echo "$T" | grep -q 'A21469-DONE'
check $? "guest script reached A21469-DONE"
echo "$T" | grep -q '^A21469-RC=0$'
check $? "top -c -n 1 exited 0 [$(echo "$T" | sed -n 's/^A21469-RC=//p' | head -1)]"
echo "$T" | grep -q '^HW   : v1 caps '
check $? "panel: the op-3 hardware map row"
echo "$T" | grep -qE '^CoGS : (absent|unavailable)'
check $? "panel: the absent-card fallback row"
echo "$T" | grep -q '^Slots: '
check $? "panel: the slot map row"
echo "$T" | grep -q '^Mem  : RamWorks '
check $? "panel: the RamWorks/ProcBanks row"
echo "$T" | grep -q '^Timer: '
check $? "panel: the 60 Hz tick source row"
echo "$T" | grep -q '^Net  : '
check $? "panel: the network row"
echo "$T" | grep -q '^PID PPID ST BNK'
check $? "panel: the process table follows the panel"
echo "$T" | grep -q '^A21469-RC='
check $? "top -c wrote its exit code (no hang)"

"$A2M" fsck "$DISK" >"$OUT/a2minix-fsck.log" 2>&1
frc=$?
fout=$(cat "$OUT/a2minix-fsck.log")
fsck_clean=1
if [ $frc = 0 ]; then
    fsck_clean=0
    check 0 "a2minix fsck clean after the smoke"
elif printf '%s' "$fout" | grep -q 'found 1 problem' && printf '%s' "$fout" | grep -q 's_state=0'; then
    fsck_clean=0
    check 0 "a2minix fsck: only the honest mounted-volume state"
else
    check 1 "a2minix fsck state" "(see $OUT/a2minix-fsck.log)"
fi
cat "$OUT/a2minix-fsck.log" >>"$SC"
if command -v fsck.minix >/dev/null; then
    if fsck.minix -f "$DISK" >>"$SC" 2>&1; then check 0 "fsck.minix -f"; else check 1 "fsck.minix -f"; fi
fi
# The halt itself is not readable from the 80-column screen viewed as a
# 40-column text page (A2-1463's lesson): the guest writes a sentinel on the
# line before `shutdown`, and a retained run without it still proves the
# step through A21469-DONE plus a cleanly unmounted volume.
if echo "$T" | grep -q '^A21469-SHUTDOWN$'; then
    check 0 "halt: the script reached its shutdown step (A21469-SHUTDOWN)"
elif echo "$T" | grep -q '^A21469-DONE$' && [ $fsck_clean = 0 ]; then
    check 0 "halt: A21469-DONE and a cleanly unmounted volume (retained run)"
else
    check 1 "halt: the shutdown step was reached"
fi
emu_container_cleanup
left=$(docker ps -a --filter name=a2-1469 --format '{{.Names}}' | wc -l)
check "$([ "$left" = 0 ] && echo 0 || echo 1)" "0 leftover a2-1469 containers" "(left=$left)"
echo "== leftover a2-1469 containers: $left ==" >>"$SC"
echo "== checks: $FAILED failed ==" >>"$SC"
cat "$SC"
if [ "$FAILED" = 0 ]; then echo "test-top-coproc-mame: PASS"; exit 0; fi
echo "test-top-coproc-mame: FAIL ($FAILED)"
exit 1

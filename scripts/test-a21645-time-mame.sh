#!/usr/bin/env bash
# A2-1645 bounded headless-MAME smoke: /bin/time formatting, exit-status
# forwarding and the WOZIX_NO_OFFLOAD plumbing, on the workstation card
# (slot 6 empty: both sha256sum runs are the 65C02 software path; the point
# is that the switch is read and the tool still produces the same digest).
#
#   scripts/test-a21645-time-mame.sh [--card IMG] [--stage-only] [--check-only DIR]
#
# Exactly one boot in the scoped container a2-1645-smoke (0 leftovers); no
# /dev/ttyUSB0, no pushes.  --stage-only stages the card + guest script and
# prints the command (0 MAME invocations); --check-only re-scores a retained
# $OUT at 0 boots.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="${A21645_CARD:-$ROOT/build/disks/maux-direct-workstation.hdv}"
OUT="$ROOT/build/a21645-mame"
FRAMES="${A21645_FRAMES:-16000}"
SECS="${A21645_SECS:-420}"
STAGE_ONLY=0
CHECK_ONLY=""
while [ $# -gt 0 ]; do
    case "$1" in
        --card) IMG=$2; shift 2 ;;
        --stage-only) STAGE_ONLY=1; shift ;;
        --check-only) CHECK_ONLY=$2; shift 2 ;;
        *) echo "usage: $0 [--card IMG] [--stage-only] [--check-only DIR]" >&2; exit 2 ;;
    esac
done
if [ -n "$CHECK_ONLY" ]; then
    OUT="$CHECK_ONLY"
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21645-time-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21645-time-mame: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a21645-time-mame: no a2minix" >&2; exit 1; }
fi
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/a21645-time.msh /root/a21645-time.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21645-time.msh >"$OUT/staged.msh" || { echo "staged script unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged.msh" scripts/a21645-time.msh || { echo "staged script differs" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
fi
if ((STAGE_ONLY)); then
    echo "test-a21645-time-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
EMU_CONTAINERS="a2-1645-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21645-time-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21645-time.msh\r'
    echo "run:  scripts/emu-run.sh -n a2-1645-smoke -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+msh>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n a2-1645-smoke -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21645-time-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
fi

SC="$OUT/scorecard.txt"
: >"$SC"
FAILED=0
check() {
    if [ "$1" = 0 ]; then echo "  ok   $2" >>"$SC"; else echo "  FAIL $2 ${3:-}" >>"$SC"; FAILED=$((FAILED + 1)); fi
}
guest_text() {
    "$A2M" cat "$DISK" "$1" 2>/dev/null | python3 -c 'import sys;d=sys.stdin.buffer.read();d=bytes(b&0x7f for b in d).replace(b"\r", b"\n");sys.stdout.write(d.decode("ascii","replace"))'
}
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21645-done | grep -q 'A21645-DONE'
check $? "guest script reached A21645-DONE (sentinel)"

s="$(guest_text /root/a21645-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
[ "$(rc_of H)" = 0 ] && guest_text /root/a21645-help | grep -q 'usage: time'
check $? "time -h prints usage, rc=0 [H=$(rc_of H)]"
[ "$(rc_of PT)" = 0 ] && guest_text /root/a21645-ptrue | grep -q '^real '
check $? "time -p true rc=0 with a real line [PT=$(rc_of PT)]"
guest_text /root/a21645-ptrue | grep -q '^user ' && guest_text /root/a21645-ptrue | grep -q '^sys '
check $? "time -p prints user and sys lines"
[ "$(rc_of PF)" = 1 ] && guest_text /root/a21645-pfalse | grep -q '^real '
check $? "time -p false forwards rc=1 [PF=$(rc_of PF)]"
[ "$(rc_of DF)" = 0 ] && guest_text /root/a21645-def | grep -q 'real '
check $? "time /bin/true (default format) rc=0 [DF=$(rc_of DF)]"
[ "$(rc_of NF)" = 127 ] && guest_text /root/a21645-miss | grep -q 'command not found'
check $? "missing command -> rc=127 + 'command not found' [NF=$(rc_of NF)]"
[ "$(rc_of NE)" = 126 ] && guest_text /root/a21645-noexec | grep -q 'cannot execute'
check $? "non-executable file -> rc=126 + 'cannot execute' [NE=$(rc_of NE)]"
[ "$(rc_of SO)" = 0 ] && guest_text /root/a21645-sha-on | grep -q '^real '
check $? "time -p sha256sum rc=0 [SO=$(rc_of SO)]"
[ "$(rc_of SF)" = 0 ]
check $? "WOZIX_NO_OFFLOAD=1 time -p sha256sum rc=0 [SF=$(rc_of SF)]"
d_on="$(guest_text /root/a21645-sha-on | sed -n 's/^\([0-9a-f]\{64\}\).*/\1/p' | head -1)"
d_off="$(guest_text /root/a21645-sha-off | sed -n 's/^\([0-9a-f]\{64\}\).*/\1/p' | head -1)"
[ -n "$d_on" ] && [ "$d_on" = "$d_off" ]
check $? "switch on/off produce the same digest ($d_on)"

echo "== console (informational) ==" >>"$SC"
[ -f "$OUT/run/screen.txt" ] && grep -E 'msh\$|A21645|System halted' "$OUT/run/screen.txt" | head -6 >>"$SC" || true
echo >>"$SC"
echo "== scorecard =="
cat "$SC"
if [ "$FAILED" = 0 ]; then
    echo "test-a21645-time-mame: PASS"
    exit 0
fi
echo "test-a21645-time-mame: FAIL ($FAILED)"
exit 1

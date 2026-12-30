#!/usr/bin/env bash
# A2-1814 bounded MAME self-smoke: the P2-a2e0-PS1-PROMPT surface on the
# workstation card (/etc/profile PS1="a2e0$ " read by the /bin/msh
# wrapper).  One -nothrottle headless boot, scoped container
# a2-1814-smoke, 0 leftovers.
#
#   scripts/test-a21814-ps1-mame.sh [--card IMG] [--frames N] [--secs N]
#                                  [--stage-only] [--check-only DIR]
#
# Scoring is host-side from the run's disk copy and the console capture:
# the prompt on the glass is a2e0$ (not msh$), hostname(1) and uname -n
# print a2e0, clean /bin/halt, fsck, 0 leftover containers.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21814_CARD:-$ROOT/build/workstation-test/ws.hdv}"
OUT="$ROOT/build/a21814-smoke"
FRAMES="${A21814_FRAMES:-16000}"
SECS="${A21814_SECS:-420}"
STAGE_ONLY=0
CHECK_ONLY=""
while [ $# -gt 0 ]; do
    case "$1" in
    --card) IMG=$2; shift 2 ;;
    --frames) FRAMES=$2; shift 2 ;;
    --secs) SECS=$2; shift 2 ;;
    --stage-only) STAGE_ONLY=1; shift ;;
    --check-only) CHECK_ONLY=$2; shift 2 ;;
    *) echo "usage: $0 [--card IMG] [--frames N] [--secs N] [--stage-only] [--check-only DIR]" >&2; exit 2 ;;
    esac
done
if [ -n "$CHECK_ONLY" ]; then
    OUT="$CHECK_ONLY"
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21814-ps1: no $OUT/run/disk.hdv" >&2; exit 1; }
    IMG="${IMG:-$OUT/card.hdv}"
fi
[ -f "$IMG" ] || { echo "test-a21814-ps1: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a21814-ps1: no a2minix" >&2; exit 1; }
fi
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/a21814-ps1.msh /root/a21814-ps1.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21814-ps1.msh >"$OUT/staged.msh" || { echo "staged script unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged.msh" scripts/a21814-ps1.msh || { echo "staged script differs" >&2; exit 1; }
    # the wrapper and the profile really are on the card
    "$A2M" cat "$CARD" /etc/profile | grep -q '^PS1="a2e0\$ "$' ||
        { echo "test-a21814-ps1: /etc/profile on the card lacks PS1" >&2; exit 1; }
    "$A2M" cat "$CARD" /bin/msh | cmp -s - build/bin/maux-llvm/mshwrap.bin ||
        { echo "test-a21814-ps1: /bin/msh is not the built wrapper" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
fi
if ((STAGE_ONLY)); then
    echo "test-a21814-ps1: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1814-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21814-ps1: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21814-ps1.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21814-ps1: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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
dump() { echo "-- $1:" >>"$SC"; guest_text "$2" | head -c "${3:-200}" | sed 's/^/   /' >>"$SC"; echo >>"$SC"; }

# 1. the interactive prompt on the 80-column console capture.  screen.txt is
# the run's own 40-column reading and garbles the 80-column screen; decode
# snap.png at 80 columns with the card's own character ROM.
echo "== console (the prompt check) ==" >>"$SC"
AZ="$ROOT/build/tools/a2screen"
FONT=""
for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
         "$(dirname "$ROOT")/wozix/roms/mame"; do
    [ -f "$c/apple2ee/342-0265-a.chr" ] && { FONT="$c/apple2ee/342-0265-a.chr"; break; }
done
if [ -x "$AZ" ] && [ -n "$FONT" ] && [ -f "$OUT/run/snap.png" ]; then
    "$AZ" -cols 80 -font "$FONT" "$OUT/run/snap.png" >"$OUT/screen80.txt" 2>/dev/null
    grep -oE '(a2e0|msh)\$' "$OUT/screen80.txt" | sort | uniq -c | sed 's/^/   /' >>"$SC"
    tail -5 "$OUT/screen80.txt" | sed 's/^/   /' >>"$SC"
    grep -q 'a2e0\$' "$OUT/screen80.txt"
    check $? "the 80-column console capture shows the a2e0\$ interactive prompt"
    grep -q 'System halted' "$OUT/screen80.txt"
    check $? "clean /bin/halt: the halt banner is on the glass"
else
    check 1 "the 80-column console capture decoded" "$AZ/$FONT/$OUT/run/snap.png"
fi

# 2. boot + the guest script's identity checks
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21814-done | grep -q 'A21814-DONE'
check $? "guest script reached A21814-DONE sentinel"
s="$(guest_text /root/a21814-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
[ "$(rc_of H)" = 0 ] && guest_text /root/a21814-h | grep -q '^a2e0$'
check $? "hostname rc=0 and prints a2e0 [H=$(rc_of H)]"
[ "$(rc_of N)" = 0 ] && guest_text /root/a21814-n | grep -q '^a2e0$'
check $? "uname -n rc=0 and prints a2e0 [N=$(rc_of N)]"
guest_text /root/a21814-byebye | grep -q 'A21814-BYEBYE'
check $? "clean bye before halt (A21814-BYEBYE sentinel)"
dump hostname /root/a21814-h 80
dump uname-n /root/a21814-n 80

# 3. the volume
"$A2M" fsck "$DISK" >"$OUT/a2minix-fsck.log" 2>&1
frc=$?
fout=$(cat "$OUT/a2minix-fsck.log")
if [ $frc = 0 ]; then
    check 0 "a2minix fsck clean after the smoke"
elif printf '%s' "$fout" | grep -q 'found 1 problem' && printf '%s' "$fout" | grep -q 's_state=0'; then
    check 0 "a2minix fsck: only the honest mounted-volume state after the halt"
else
    check 1 "a2minix fsck state" "(see $OUT/a2minix-fsck.log)"
fi
emu_container_cleanup
left=$(docker ps -a --filter name="$CONTAINER" --format '{{.Names}}' | wc -l)
check "$([ "$left" = 0 ] && echo 0 || echo 1)" "0 leftover $CONTAINER containers" "(left=$left)"
echo "== leftover $CONTAINER containers: $left ==" >>"$SC"
echo "== checks: $FAILED failed ==" >>"$SC"
cat "$SC"
if [ "$FAILED" = 0 ]; then echo "test-a21814-ps1-mame: PASS"; exit 0; fi
echo "test-a21814-ps1-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1

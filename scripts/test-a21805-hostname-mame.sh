#!/usr/bin/env bash
# A2-1805 bounded MAME self-smoke: the a2e0 hostname surface on the
# workstation card (/etc/hostname + /etc/hosts + the 0035 uname -n maux
# patch). One -nothrottle headless boot, scoped container a2-1805-smoke,
# 0 leftovers.
#
#   scripts/test-a21805-hostname-mame.sh [--card IMG] [--frames N] [--secs N]
#                                     [--stage-only] [--check-only DIR]
#
# Scoring is host-side from the run's disk copy: clean boot, hostname(1)
# prints a2e0, uname -n prints a2e0, uname -a is "Wozix a2e0 ... 65c02",
# host resolves a2e0 / a2e0.wozix.org to 10.42.0.2 and apple2e still
# resolves, fsck, 0 leftover containers.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21805_CARD:-$ROOT/build/disks/a2-1805-ws.hdv}"
OUT="$ROOT/build/a21805-smoke"
FRAMES="${A21769_FRAMES:-16000}"
SECS="${A21769_SECS:-420}"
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
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21805-hostname: no $OUT/run/disk.hdv" >&2; exit 1; }
    IMG="${IMG:-$OUT/card.hdv}"
fi
[ -f "$IMG" ] || { echo "test-a21805-hostname: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a21805-hostname: no a2minix" >&2; exit 1; }
fi
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/a21805-hostname.msh /root/a21805-hostname.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21805-hostname.msh >"$OUT/staged.msh" || { echo "staged script unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged.msh" scripts/a21805-hostname.msh || { echo "staged script differs" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
fi
if ((STAGE_ONLY)); then
    echo "test-a21805-hostname: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1805-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21805-hostname: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21805-hostname.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21805-hostname: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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
echo "== console (informational) ==" >>"$SC"
if [ -f "$OUT/run/screen.txt" ]; then
    grep -E '(msh|a2e0)\$|A21805|System halted' "$OUT/run/screen.txt" | head -6 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21805-done | grep -q 'A21805-DONE'
check $? "guest script reached A21805-DONE sentinel"
s="$(guest_text /root/a21805-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
[ "$(rc_of H)" = 0 ] && guest_text /root/a21805-hostname | grep -q '^a2e0$'
check $? "hostname rc=0 and prints a2e0 [H=$(rc_of H)]"
[ "$(rc_of N)" = 0 ] && guest_text /root/a21805-unamen | grep -q '^a2e0$'
check $? "uname -n rc=0 and prints a2e0 (0035 patch reads /etc/hostname) [N=$(rc_of N)]"
[ "$(rc_of A)" = 0 ] && guest_text /root/a21805-unamea | grep -qE '^Wozix a2e0 1\.0 1\.0(\+g[0-9a-f]{8}\+[0-9]{4})? 65c02$'
check $? "uname -a rc=0: Wozix a2e0 1.0 <version> 65c02 [A=$(rc_of A)]"
[ "$(rc_of W)" = 0 ] && guest_text /root/a21805-hostwoz0 | grep -q '10\.42\.0\.2'
check $? "host a2e0 rc=0 and resolves 10.42.0.2 [W=$(rc_of W)]"
[ "$(rc_of F)" = 0 ] && guest_text /root/a21805-hostfqdn | grep -q '10\.42\.0\.2'
check $? "host a2e0.wozix.org rc=0 and resolves 10.42.0.2 [F=$(rc_of F)]"
[ "$(rc_of E)" = 0 ] && guest_text /root/a21805-hostapple2e | grep -q '10\.42\.0\.2' \
    && guest_text /root/a21805-hostapple2e | grep -q '127\.0\.0\.1'
check $? "host apple2e rc=0, alias keeps 127.0.0.1 and gains 10.42.0.2 [E=$(rc_of E)]"
guest_text /root/a21805-byebye | grep -q 'A21805-BYEBYE'
check $? "clean bye (A21805-BYEBYE sentinel)"
dump hostname /root/a21805-hostname 120
dump uname-n /root/a21805-unamen 120
dump uname-a /root/a21805-unamea 200
dump host-a2e0 /root/a21805-hostwoz0 160
dump host-fqdn /root/a21805-hostfqdn 160
dump host-apple2e /root/a21805-hostapple2e 160
"$A2M" fsck "$DISK" >"$OUT/a2minix-fsck.log" 2>&1
frc=$?
fout=$(cat "$OUT/a2minix-fsck.log")
if [ $frc = 0 ]; then
    check 0 "a2minix fsck clean after the smoke"
elif printf '%s' "$fout" | grep -q 'found 1 problem' && printf '%s' "$fout" | grep -q 's_state=0'; then
    check 0 "a2minix fsck: only the honest mounted-volume state after bye"
else
    check 1 "a2minix fsck state" "(see $OUT/a2minix-fsck.log)"
fi
emu_container_cleanup
left=$(docker ps -a --filter name="$CONTAINER" --format '{{.Names}}' | wc -l)
check "$([ "$left" = 0 ] && echo 0 || echo 1)" "0 leftover $CONTAINER containers" "(left=$left)"
echo "== leftover $CONTAINER containers: $left ==" >>"$SC"
echo "== checks: $FAILED failed ==" >>"$SC"
cat "$SC"
if [ "$FAILED" = 0 ]; then echo "test-a21805-hostname-mame: PASS"; exit 0; fi
echo "test-a21805-hostname-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1

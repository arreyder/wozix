#!/usr/bin/env bash
# A2-1785 bounded MAME self-smoke: jq's raw-I/O fix on the A2-1775
# workstation card. One -nothrottle headless boot, scoped container
# a2-1785-smoke, 0 leftovers.
#
#   scripts/test-a21785-smoke-mame.sh [--card IMG] [--frames N] [--secs N]
#                                     [--stage-only] [--check-only DIR]
#
# Scoring is host-side from the run's disk copy: clean boot, jq's file path
# (the A2-1643 defect: stdio's buffered read printed "jq: bad value"), the
# 4096/4097 boundary, the error branches, stat/lsx/tree, fsck, 0 leftovers.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21785_CARD:-$ROOT/build/workstation-test/ws.hdv}"
OUT="$ROOT/build/a21785-smoke"
FRAMES="${A21785_FRAMES:-16000}"
SECS="${A21785_SECS:-420}"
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
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21785-smoke: no $OUT/run/disk.hdv" >&2; exit 1; }
    IMG="${IMG:-$OUT/card.hdv}"
fi
[ -f "$IMG" ] || { echo "test-a21785-smoke: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a21785-smoke: no a2minix" >&2; exit 1; }
fi
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/a21785-jq.msh /root/a21785-jq.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21785-jq.msh >"$OUT/staged.msh" || { echo "staged script unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged.msh" scripts/a21785-jq.msh || { echo "staged script differs" >&2; exit 1; }
    # Fixtures staged from the host: exact bytes, no guest printf.
    python3 - "$OUT" <<'PY'
import sys
out = sys.argv[1]
open(out + '/fixture.json', 'wb').write(b'{"a":[1,2,3],"b":"x"}\n')
open(out + '/fixture-empty.json', 'wb').write(b'')
open(out + '/fixture-big.json', 'wb').write(b'"' + b'a' * 4095 + b'"')   # 4097 B
PY
    "$A2M" put "$CARD" "$OUT/fixture.json" /root/a21785.json --mode 0644 >/dev/null
    "$A2M" put "$CARD" "$OUT/fixture-empty.json" /root/a21785-empty --mode 0644 >/dev/null
    "$A2M" put "$CARD" "$OUT/fixture-big.json" /root/a21785-big --mode 0644 >/dev/null
    "$A2M" ls "$CARD" /root | grep -q a21785-big || { echo "fixtures missing" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "probe: $(stat -c %s scripts/a21785-jq.msh) B (msh slurp ceiling on this line is ~2 KiB)"
fi
if ((STAGE_ONLY)); then
    echo "test-a21785-smoke: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1785-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21785-smoke: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21785-jq.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21785-smoke: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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
    grep -E 'msh\$|A21785|System halted' "$OUT/run/screen.txt" | head -6 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21785-done | grep -q 'A21785-DONE'
check $? "guest script reached A21785-DONE sentinel"
s="$(guest_text /root/a21785-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
[ "$(rc_of JF)" = 0 ] && guest_text /root/a21785-file | grep -qx '{"a":\[1,2,3\],"b":"x"}'
check $? "jq FILE (the A2-1643 defect) rc=0 and echoes the document [JF=$(rc_of JF)]"
[ "$(rc_of JQ)" = 0 ] && [ "$(guest_text /root/a21785-filt | tr -d '\n')" = 2 ]
check $? "jq '.a[1]' FILE rc=0 and prints 2 [JQ=$(rc_of JQ)]"
[ "$(rc_of JP)" = 0 ] && guest_text /root/a21785-stdin | grep -qx '{"a":\[1,2,3\],"b":"x"}'
check $? "jq reading stdin rc=0 [JP=$(rc_of JP)]"
[ "$(rc_of JM)" = 1 ] && guest_text /root/a21785-miss | grep -q 'cannot open'
check $? "missing file rc=1 and 'cannot open' [JM=$(rc_of JM)]"
[ "$(rc_of JE)" = 1 ] && guest_text /root/a21785-emptyout | grep -q 'empty input'
check $? "empty file rc=1 and 'empty input' [JE=$(rc_of JE)]"
[ "$(rc_of JB)" = 1 ] && guest_text /root/a21785-badf | grep -q 'bad filter'
check $? "bad filter rc=1 and 'bad filter' [JB=$(rc_of JB)]"
[ "$(rc_of JT)" = 1 ] && guest_text /root/a21785-bigout | grep -q 'input too large (max 4096 bytes)'
check $? "4097-byte input rc=1 and the max message [JT=$(rc_of JT)]"
[ "$(rc_of JH)" = 0 ] && guest_text /root/a21785-h | grep -q 'usage: jq'
check $? "jq -h rc=0 and prints usage [JH=$(rc_of JH)]"
[ "$(rc_of ST)" = 0 ] && guest_text /root/a21785-stat | grep -q 'a21785.json'
check $? "stat runs on the fixture [ST=$(rc_of ST)]"
[ "$(rc_of LX)" = 0 ] && guest_text /root/a21785-lsx | grep -q 'a21785.json'
check $? "lsx lists the fixture [LX=$(rc_of LX)]"
[ "$(rc_of TR)" = 0 ] && guest_text /root/a21785-tree | grep -q 'a21785'
check $? "tree walks /root [TR=$(rc_of TR)]"
dump jq-file /root/a21785-file 120
dump jq-filt /root/a21785-filt 80
dump jq-miss /root/a21785-miss 160
dump jq-big /root/a21785-bigout 160
dump stat /root/a21785-stat 200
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
if [ "$FAILED" = 0 ]; then echo "test-a21785-smoke-mame: PASS"; exit 0; fi
echo "test-a21785-smoke-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1

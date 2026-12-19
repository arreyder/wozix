#!/usr/bin/env bash
# A2-1958 bounded MAME self-smoke: the boot micro-driver loader with the
# A2-1920 wide (56-byte) directory entries.  One -nothrottle headless boot,
# scoped container a2-1958-smoke, 0 leftovers.
#
# The fix (os/maux/direct/direct.s) walks /lib/drv with the directory
# block's $23 entry length instead of a hardcoded 39, so the drivers load
# again on a wide-entry card.  Scoring is host-side from the run's disk
# copy:
#   * /var/log/dmesg carries a "[ OK ] Driver nsc:", "Driver w5100:" and
#     "Driver cogs:" line (the pre-fix card has none);
#   * clean boot to /bin/msh and the guest script's sentinel;
#   * a2minix fsck clean (or only the honest mounted state after the halt);
#   * 0 leftover a2-1958-smoke containers.
#
#   scripts/test-a21958-drv-mame.sh [--card IMG] [--frames N] [--secs N]
#                                   [--stage-only] [--check-only DIR]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21958_CARD:-$ROOT/build/workstation-test/ws.hdv}"
OUT="$ROOT/build/a21958-smoke"
FRAMES="${A21958_FRAMES:-16000}"
SECS="${A21958_SECS:-420}"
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
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21958-drv: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21958-drv: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a21958-drv: no a2minix" >&2; exit 1; }
fi
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/a21958-drv.msh /root/a21958-drv.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21958-drv.msh | cmp -s - scripts/a21958-drv.msh ||
        { echo "test-a21958-drv: staged script differs" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
fi
if ((STAGE_ONLY)); then
    echo "test-a21958-drv: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1958-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21958-drv: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21958-drv.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21958-drv: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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

guest_text /var/log/dmesg >"$OUT/dmesg.txt"
echo "== dmesg Driver lines ==" >>"$SC"
grep -E 'Driver (nsc|w5100|cogs):' "$OUT/dmesg.txt" | sed 's/^/   /' >>"$SC"
grep -q 'Driver nsc:' "$OUT/dmesg.txt"
check $? "boot log: a Driver nsc line (pre-fix: none)"
grep -q 'Driver w5100:' "$OUT/dmesg.txt"
check $? "boot log: a Driver w5100 line (pre-fix: none)"
grep -q 'Driver cogs:' "$OUT/dmesg.txt"
check $? "boot log: a Driver cogs line (pre-fix: none)"
grep -q 'Starting /bin/msh' "$OUT/dmesg.txt"
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21958-done | grep -q 'A21958-DONE'
check $? "guest script reached A21958-DONE sentinel"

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
if [ "$FAILED" = 0 ]; then echo "test-a21958-drv-mame: PASS"; exit 0; fi
echo "test-a21958-drv-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1

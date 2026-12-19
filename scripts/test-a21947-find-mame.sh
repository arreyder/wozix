#!/usr/bin/env bash
# A2-1947 bounded MAME smoke: patched find (0036 ABSROOT) on the guest.
# One -nothrottle headless boot, scoped container, 0 leftovers.
# Stages third_party/src/maux-patched/build/find.bin as /bin/find on a
# direct-workstation card copy (equivalent staging to the playground
# BIN/FIND route; the playground card build is blocked by the
# pre-existing Bank-59 e2e link failure at this base, see report),
# runs scripts/a21947-find.msh, and scores host-side from the run disk:
# FINDREL=0 with tarin entries, FINDABS=0 with /bin entries.
#
#   scripts/test-a21947-find-mame.sh [--card IMG] [--frames N] [--secs N]
#                                    [--stage-only] [--check-only DIR]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21947_CARD:-}"
if [ -z "$IMG" ]; then
    for c in "$ROOT/build/disks/maux-direct-workstation.hdv" \
             "$ROOT/../a2-1935/build/disks/maux-direct-workstation.hdv"; do
        [ -f "$c" ] && { IMG="$c"; break; }
    done
fi
OUT="$ROOT/build/a21947-smoke"
FRAMES="${A21947_FRAMES:-16000}"
SECS="${A21947_SECS:-420}"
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
[ -n "$IMG" ] && [ -f "$IMG" ] || { echo "test-a21947-find-mame: no card image (build one or pass --card)" >&2; exit 1; }
FBIN="$ROOT/third_party/src/maux-patched/build/find.bin"
[ -f "$FBIN" ] || { echo "test-a21947-find-mame: no patched find.bin at $FBIN (run os/maux/build.sh patched)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { echo "test-a21947-find-mame: no a2minix (go build ./cmd/a2minix)" >&2; exit 1; }
if [ -n "$CHECK_ONLY" ]; then
    OUT="$CHECK_ONLY"
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21947-find-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
else
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    # Direct-workstation tools carry their load address in gid ($0800).
    "$A2M" rm "$CARD" /bin/find >/dev/null 2>&1 || true
    "$A2M" put "$CARD" "$FBIN" /bin/find --mode 0755 --gid 2048 >/dev/null
    "$A2M" put "$CARD" "$ROOT/scripts/a21947-find.msh" /root/a21947.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /bin/find | cmp -s - "$FBIN" ||
        { echo "staged /bin/find differs from patched find.bin" >&2; exit 1; }
    "$A2M" stat "$CARD" /bin/find | grep -q 'gid: 2048' ||
        { echo "staged /bin/find lost the \$0800 load address" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "find.bin: $(sha256sum "$FBIN" | cut -d' ' -f1) $(stat -c %s "$FBIN") B"
fi
if ((STAGE_ONLY)); then
    echo "test-a21947-find-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1947-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21947-find-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21947.msh\r'
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21947-find-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
    echo "emu-run rc=$run_rc"
fi
SC="$OUT/scorecard.txt"
: >"$SC"
FAILED=0
check() {
    if [ "$1" = 0 ]; then echo "  ok   $2" >>"$SC"; else echo "  FAIL $2 ${3:-}" >>"$SC"; FAILED=$((FAILED + 1)); fi
}
guest_text() {
    "$A2M" cat "$DISK" "$1" 2>/dev/null | python3 -c 'import sys;d=sys.stdin.buffer.read();d=bytes(b&0x7f for b in d).replace(bytes([13]), bytes([10]));sys.stdout.write(d.decode("ascii","replace"))'
}
if [ -f "$OUT/run/screen.txt" ]; then
    grep -E 'msh|FINDREL|A21947' "$OUT/run/screen.txt" | head -n 10 >>"$SC" || true
fi
guest_text /root/a21947-done | grep -q 'A21947-DONE'
check $? "guest script reached A21947-DONE sentinel"
s="$(guest_text /root/a21947-s)"
echo "== guest rc summary: $(echo "$s" | tr '\\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\\([0-9]*\\)$/\\1/p" | head -1; }
[ "$(rc_of FINDREL)" = 0 ]
check $? "find tarin (relative) rc=0 [FINDREL=$(rc_of FINDREL)]"
[ "$(rc_of FINDABS)" = 0 ]
check $? "find /bin (absolute) rc=0 [FINDABS=$(rc_of FINDABS)]"
rel="$(guest_text /root/findrel.out)"
echo "$rel" >>"$SC"
echo "$rel" | grep -q 'tarin/a.txt'
check $? "find tarin output names tarin/a.txt"
echo "$rel" | grep -q 'tarin/sub/b.txt'
check $? "find tarin output names tarin/sub/b.txt"
abs="$(guest_text /root/findabs.out)"
echo "$abs" | grep -q '/bin/find'
check $? "find /bin output names /bin/find"
left=$(emu_container_left 2>/dev/null || echo "?")
echo "containers still running (ours): $left" >>"$SC"
cat "$SC"
if [ "$FAILED" = 0 ]; then echo "test-a21947-find-mame: PASS"; else echo "test-a21947-find-mame: FAIL ($FAILED)"; exit 1; fi

#!/usr/bin/env bash
# A2-1839 bounded MAME self-smoke: cmp/comm on the guest SDK.
#
# One -nothrottle headless boot (a2-1839-smoke, 0 leftovers): /bin/cmp and
# /bin/comm are the committed builds, staged on a direct-workstation card
# with four fixture pairs.  Scoring is host-side from the run's disk copy:
#   * fixed cmp reports the true 66,000-byte offset (the pre-fix wrap needs
#     a per-byte guest run too slow for this window and is proven by
#     scripts/probe-a21839-cmp16.py under a2emu65);
#   * cmp -s identical files rc 0; cmp -l octal stream exact;
#   * comm / comm -12 merged streams exact.
#
#   scripts/test-a21839-smoke-mame.sh [--card IMG] [--frames N] [--secs N]
#                                     [--stage-only] [--check-only DIR]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21839_CARD:-$ROOT/build/workstation-test/ws.hdv}"
OUT="$ROOT/build/a21839-smoke"
FRAMES="${A21839_FRAMES:-16000}"
SECS="${A21839_SECS:-420}"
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
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21839-smoke-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21839-smoke-mame: no card $IMG (build one first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { echo "test-a21839-smoke-mame: no a2minix" >&2; exit 1; }
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    # fixtures (decode-neutral: < 0x80, no CR) + host-side expectations
    python3 - "$OUT" <<'PY'
import pathlib, sys
out = pathlib.Path(sys.argv[1])
(out / "big1").write_bytes(b"a" * 65999 + b"b")
(out / "big2").write_bytes(b"a" * 65999 + b"c")
(out / "same1").write_bytes(b"alpha\nbeta\ngamma\n")
(out / "same2").write_bytes(b"alpha\nbeta\ngamma\n")
(out / "l1").write_bytes(b"ab\ncd\n")
(out / "l2").write_bytes(b"ac\nde\n")
(out / "c1").write_bytes(b"a\nb\nd\ng\n")
(out / "c2").write_bytes(b"b\nc\nd\ne\n")
(out / "expected-big-fixed").write_bytes(
    b"/root/big1 /root/big2 differ: byte 66000, line 1\n")
(out / "expected-l").write_bytes(b"2 142 143\n4 143 144\n5 144 145\n")
(out / "expected-comm").write_bytes(b"a\n\t\tb\n\tc\n\t\td\n\te\ng\n")
(out / "expected-comm12").write_bytes(b"b\nd\n")  # -12 drops the tab separators too
print("fixtures written")
PY
    # host-side consistency: GNU agrees on the terminated, padding-free cases
    ( cd "$OUT" && LC_ALL=C cmp -l l1 l2 > gnu-l; [ $? = 1 ] && cmp -s gnu-l expected-l ) ||
        { echo "host GNU cmp -l disagrees with the expected octal stream" >&2; exit 1; }
    ( cd "$OUT" && LC_ALL=C comm c1 c2 > gnu-comm && cmp -s gnu-comm expected-comm ) ||
        { echo "host GNU comm disagrees with the expected merge" >&2; exit 1; }
    ( cd "$OUT" && LC_ALL=C comm -12 c1 c2 > gnu-comm12 && cmp -s gnu-comm12 expected-comm12 ) ||
        { echo "host GNU comm -12 disagrees with the expected merge" >&2; exit 1; }
    ( cd "$OUT" && LC_ALL=C cmp big1 big2 > gnu-big 2>&1
      grep -q 'differ: char 66000, line 1' gnu-big ) ||
        { echo "host GNU cmp does not see the 66,000-byte offset" >&2; exit 1; }
    # direct-workstation binaries carry their load address in gid ($0800)
    for t in cmp comm; do
        "$A2M" rm "$CARD" /bin/$t >/dev/null 2>&1 || true
        "$A2M" put "$CARD" build/bin/maux-llvm/$t.bin /bin/$t --mode 0755 --gid 2048 >/dev/null
        "$A2M" stat "$CARD" /bin/$t | grep -q 'gid: 2048' ||
            { echo "staged /bin/$t lost the \$0800 load address" >&2; exit 1; }
        "$A2M" cat "$CARD" /bin/$t | cmp -s - build/bin/maux-llvm/$t.bin ||
            { echo "staged /bin/$t differs" >&2; exit 1; }
    done
    for f in big1 big2 same1 same2 l1 l2 c1 c2; do
        "$A2M" rm "$CARD" /root/$f >/dev/null 2>&1 || true
        "$A2M" put "$CARD" "$OUT/$f" /root/$f --mode 0644 >/dev/null
        "$A2M" cat "$CARD" /root/$f | cmp -s - "$OUT/$f" ||
            { echo "staged /root/$f differs" >&2; exit 1; }
    done
    "$A2M" put "$CARD" scripts/a21839-smoke.msh /root/a21839-smoke.msh --mode 0755 >/dev/null
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "cmp.bin $(stat -c %s build/bin/maux-llvm/cmp.bin) B, comm.bin $(stat -c %s build/bin/maux-llvm/comm.bin) B"
fi
if ((STAGE_ONLY)); then
    echo "test-a21839-smoke-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1839-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21839-smoke-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21839-smoke.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21839-smoke-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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
    grep -E 'msh\$|A21839|System halted' "$OUT/run/screen.txt" | head -6 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21839-done | grep -q 'A21839-DONE'
check $? "guest script reached A21839-DONE sentinel"
s="$(guest_text /root/a21839-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
guest_text /root/a21839-big-fixed >"$OUT/big-fixed.txt"
guest_text /root/a21839-l >"$OUT/l.txt"
guest_text /root/a21839-comm >"$OUT/comm.txt"
guest_text /root/a21839-comm12 >"$OUT/comm12.txt"
guest_text /root/a21839-same >"$OUT/same.txt"
[ "$(rc_of FIX)" = 1 ]
check $? "fixed cmp differs rc=1 [FIX=$(rc_of FIX)]"
cmp -s "$OUT/big-fixed.txt" "$OUT/expected-big-fixed"
check $? "fixed cmp reports the true byte 66000 offset"
[ "$(rc_of SAME)" = 0 ] && [ ! -s "$OUT/same.txt" ]
check $? "cmp -s identical files rc=0, no output"
[ "$(rc_of L)" = 1 ] && cmp -s "$OUT/l.txt" "$OUT/expected-l"
check $? "cmp -l octal stream exact [L=$(rc_of L)]"
[ "$(rc_of COMM)" = 0 ] && cmp -s "$OUT/comm.txt" "$OUT/expected-comm"
check $? "comm mixed-column stream exact [COMM=$(rc_of COMM)]"
[ "$(rc_of COMM12)" = 0 ] && cmp -s "$OUT/comm12.txt" "$OUT/expected-comm12"
check $? "comm -12 stream exact [COMM12=$(rc_of COMM12)]"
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
if [ "$FAILED" = 0 ]; then echo "test-a21839-smoke-mame: PASS"; exit 0; fi
echo "test-a21839-smoke-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1

#!/usr/bin/env bash
# A2-1835 bounded MAME self-smoke: tree on the guest SDK's single-slot
# readdir, fixed /bin/tree vs the base revision staged as /root/tree-base.
# One -nothrottle headless boot, scoped container a2-1835-smoke, 0 leftovers.
#
#   scripts/test-a21835-tree-mame.sh [--card IMG] [--frames N] [--secs N]
#                                    [--stage-only] [--check-only DIR]
#
# The card must be a direct-workstation image (default
# build/workstation-test/ws.hdv).  Scoring is host-side from the run's disk
# copy: clean boot, the fixed listing equals a2minix's /bin entry set exactly
# (no shifts, no duplicates), the base revision's listing differs, and tree
# on /root succeeds.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21835_CARD:-$ROOT/build/workstation-test/ws.hdv}"
OUT="$ROOT/build/a21835-smoke"
FRAMES="${A21835_FRAMES:-16000}"
SECS="${A21835_SECS:-420}"
BASE="${A21835_BASE:-57d3ba43}"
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
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21835-tree-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21835-tree-mame: no card $IMG (build one first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { echo "test-a21835-tree-mame: no a2minix" >&2; exit 1; }
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    # Base revision binary from git, built with the same driver as the Makefile.
    git show "$BASE:apps/maux/tree.c" >"$OUT/tree-base.c"
    ( cd "$ROOT" && TMPDIR="$ROOT/build/tmp" MAUX_NOSTDIO=1 \
        sdk/maux/bin/mos-maux-clang -Oz -I apps/maux -o "$OUT/tree-base.bin" "$OUT/tree-base.c" ) ||
        { echo "test-a21835-tree-mame: base tree.bin build failed" >&2; exit 1; }
    "$A2M" rm "$CARD" /bin/tree >/dev/null 2>&1 || true
    # Direct-workstation tools carry their load address in gid ($0800), the
    # way `a2minix populate ... --exec-aux '$0800'` stages them (A2-1191);
    # without it the loader refuses the file and msh reports rc 126.
    "$A2M" put "$CARD" build/bin/maux-llvm/tree.bin /bin/tree --mode 0755 --gid 2048 >/dev/null
    "$A2M" put "$CARD" "$OUT/tree-base.bin" /root/tree-base --mode 0755 --gid 2048 >/dev/null
    "$A2M" put "$CARD" scripts/a21835-tree.msh /root/a21835-tree.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /bin/tree | cmp -s - build/bin/maux-llvm/tree.bin ||
        { echo "staged /bin/tree differs" >&2; exit 1; }
    "$A2M" stat "$CARD" /bin/tree | grep -q 'gid: 2048' ||
        { echo "staged /bin/tree lost the $0800 load address" >&2; exit 1; }
    "$A2M" stat "$CARD" /root/tree-base | grep -q 'gid: 2048' ||
        { echo "staged /root/tree-base lost the $0800 load address" >&2; exit 1; }
    "$A2M" ls "$CARD" /bin >"$OUT/host-bin-ls.txt" ||
        { echo "a2minix ls /bin failed" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "base tree: $(sha256sum "$OUT/tree-base.bin" | cut -d' ' -f1) $(stat -c %s "$OUT/tree-base.bin") B"
    echo "fixture: $(wc -l <"$OUT/host-bin-ls.txt") /bin entries"
fi
if ((STAGE_ONLY)); then
    echo "test-a21835-tree-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1835-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21835-tree-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21835-tree.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21835-tree-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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
    grep -E 'msh\$|A21835|System halted' "$OUT/run/screen.txt" | head -6 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21835-done | grep -q 'A21835-DONE'
check $? "guest script reached A21835-DONE sentinel"
s="$(guest_text /root/a21835-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
guest_text /root/a21835-bin >"$OUT/fixed.txt"
guest_text /root/a21835-bin-base >"$OUT/base.txt"
guest_text /root/a21835-root >"$OUT/root.txt"
[ "$(rc_of BIN)" = 0 ]
check $? "fixed tree /bin rc=0 [BIN=$(rc_of BIN)]"
[ "$(rc_of BASE)" = 0 ]
check $? "base tree /bin rc=0 [BASE=$(rc_of BASE)]"
[ "$(rc_of ROOT)" = 0 ]
check $? "fixed tree /root rc=0 [ROOT=$(rc_of ROOT)]"
python3 - "$OUT/fixed.txt" "$OUT/base.txt" "$OUT/host-bin-ls.txt" <<'PY'
import re, sys
def names(path):
    out = []
    for ln in open(path, errors="replace").read().splitlines():
        m = re.match(r'^((?:\|   )*)(?:\|-- |`-- )(.*)$', ln)
        if m:
            out.append((m.group(1) == "", m.group(2)))
    return out
fixed = names(sys.argv[1])
base = names(sys.argv[2])
want = sorted(l.strip() for l in open(sys.argv[3]) if l.strip())
fw = sorted(n for d, n in fixed if d)
bw = sorted(n for d, n in base if d)
print(f"fixed top-level: {len(fw)}, base top-level: {len(bw)}, a2minix /bin: {len(want)}")
ok = fw == want
print("fixed_set_exact=" + ("1" if ok else "0"),
      "base_set_differs=" + ("1" if bw != want else "0"),
      "fixed_dupes=" + ("1" if len(set(fw)) != len(fw) else "0"),
      "base_dupes=" + ("1" if len(set(bw)) != len(bw) else "0"))
sys.exit(0 if ok and bw != want else 1)
PY
check $? "fixed /bin listing is the exact a2minix entry set and the base revision differs (host-scored)"
if [ "$(rc_of ROOT)" = 0 ]; then
    guest_text /root/a21835-root | grep -q 'tree-base'
    check $? "tree /root lists the staged tree-base binary"
else
    check 1 "tree /root listing" "(rc=$(rc_of ROOT))"
fi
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
if [ "$FAILED" = 0 ]; then echo "test-a21835-tree-mame: PASS"; exit 0; fi
echo "test-a21835-tree-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1

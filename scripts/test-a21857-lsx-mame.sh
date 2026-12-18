#!/usr/bin/env bash
# A2-1857 bounded MAME self-smoke: lsx -R on nested+sibling trees.
# Stages the head build as /bin/lsx and the base revision (681d2b58) as
# /root/lsx-base, plus two fixtures: /root/ldir (the A2-1856 regression
# shape: alpha..juliet, sub with sfile1/sfile2, then zdir) and
# /root/ldir2 (sub with 20 files, more than the whole outer directory, so
# the shared names[] sibling bug shows too).  One scoped -nothrottle
# headless boot in container a2-1857-smoke (0 leftovers); scoring is
# host-side from the run's disk copy.  Expected: head == base == the
# exact ldir transcript (the guest regression), head == the exact ldir2
# transcript while the base still drops zdir there.
#
#   scripts/test-a21857-lsx-mame.sh [--card IMG] [--frames N] [--secs N]
#                                    [--stage-only] [--check-only DIR]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21857_CARD:-$ROOT/build/workstation-test/ws.hdv}"
OUT="$ROOT/build/a21857-smoke"
FRAMES="${A21857_FRAMES:-32000}"
SECS="${A21857_SECS:-900}"
BASE="${A21857_BASE:-681d2b58}"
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
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21857-lsx-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21857-lsx-mame: no card $IMG (build one first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { echo "test-a21857-lsx-mame: no a2minix" >&2; exit 1; }
NAMES="alpha bravo charlie delta echo foxtrot golf hotel india juliet"
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    mkdir -p "$OUT/base-src"
    git show "$BASE:apps/maux/lsx.c" >"$OUT/base-src/lsx.c"
    git show "$BASE:apps/maux/lsx_core.h" >"$OUT/base-src/lsx_core.h"
    ( cd "$ROOT" && TMPDIR="$ROOT/build/tmp" MAUX_NOSTDIO=1 \
        sdk/maux/bin/mos-maux-clang -Oz -iquote "$OUT/base-src" -I apps/maux \
        -o "$OUT/lsx-base.bin" "$OUT/base-src/lsx.c" ) ||
        { echo "test-a21857-lsx-mame: base lsx.bin build failed" >&2; exit 1; }
    "$A2M" rm "$CARD" /bin/lsx >/dev/null 2>&1 || true
    # Direct-workstation tools carry their load address in gid ($0800).
    "$A2M" put "$CARD" build/bin/maux-llvm/lsx.bin /bin/lsx --mode 0755 --gid 2048 >/dev/null
    "$A2M" put "$CARD" "$OUT/lsx-base.bin" /root/lsx-base --mode 0755 --gid 2048 >/dev/null
    "$A2M" put "$CARD" scripts/a21857-lsx.msh /root/a21857-lsx.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /bin/lsx | cmp -s - build/bin/maux-llvm/lsx.bin ||
        { echo "staged /bin/lsx differs" >&2; exit 1; }
    for p in /bin/lsx /root/lsx-base; do
        "$A2M" stat "$CARD" "$p" | grep -q 'gid: 2048' ||
            { echo "staged $p lost the \$0800 load address" >&2; exit 1; }
    done
    # Fixtures: ldir (A2-1856 shape) and ldir2 (many-entry nested sub).
    for d in /root/ldir /root/ldir/sub /root/ldir/zdir \
             /root/ldir2 /root/ldir2/sub /root/ldir2/zdir; do
        "$A2M" mkdir "$CARD" "$d" >/dev/null 2>&1 || true
    done
    printf 'x\n' >"$OUT/fx-x"
    printf 'y\n' >"$OUT/fx-y"
    for n in $NAMES; do
        "$A2M" put "$CARD" "$OUT/fx-x" "/root/ldir/$n" --mode 0644 >/dev/null
        "$A2M" put "$CARD" "$OUT/fx-x" "/root/ldir2/$n" --mode 0644 >/dev/null
    done
    "$A2M" put "$CARD" "$OUT/fx-y" /root/ldir/sub/sfile1 --mode 0644 >/dev/null
    "$A2M" put "$CARD" "$OUT/fx-y" /root/ldir/sub/sfile2 --mode 0644 >/dev/null
    for k in $(seq -w 1 20); do
        "$A2M" put "$CARD" "$OUT/fx-y" "/root/ldir2/sub/sfile$k" --mode 0644 >/dev/null
    done
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "lsx head: $(sha256sum build/bin/maux-llvm/lsx.bin | cut -d' ' -f1) $(stat -c %s build/bin/maux-llvm/lsx.bin) B"
    echo "lsx base: $(sha256sum "$OUT/lsx-base.bin" | cut -d' ' -f1) $(stat -c %s "$OUT/lsx-base.bin") B"
fi
if ((STAGE_ONLY)); then
    echo "test-a21857-lsx-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1857-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21857-lsx-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21857-lsx.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21857-lsx-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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

echo "== console (informational) ==" >>"$SC"
if [ -f "$OUT/run/screen.txt" ]; then
    grep -E 'msh\$|A21857|a21857-' "$OUT/run/screen.txt" | head -8 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21857-s | grep -q 'A21857-DONE'
check $? "guest script reached A21857-DONE sentinel"
s="$(guest_text /root/a21857-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
for pair in "H1:head -R ldir" "B1:base -R ldir" "H2:head -R ldir2"; do
    k=${pair%%:*}; name=${pair#*:}
    [ "$(rc_of "$k")" = 0 ]
    check $? "$name rc=0 [$k=$(rc_of "$k")]"
done
echo "== informational: base -R ldir2 rc=$(rc_of B2) (shared sibling bug) ==" >>"$SC"
guest_text /root/a21857-h1.log >"$OUT/head-ldir.txt"
guest_text /root/a21857-b1.log >"$OUT/base-ldir.txt"
guest_text /root/a21857-h2.log >"$OUT/head-ldir2.txt"
guest_text /root/a21857-b2.log >"$OUT/base-ldir2.txt"
python3 - "$OUT/head-ldir.txt" "$OUT/base-ldir.txt" \
    "$OUT/head-ldir2.txt" "$OUT/base-ldir2.txt" "$NAMES" <<'PY'
import sys
h1, b1, h2, b2 = (open(p, errors="replace").read() for p in sys.argv[1:5])
names = sys.argv[5].split()

def expect(root, subfiles):
    lines = names + ["sub", "zdir", "", root + "/sub:"] + subfiles + \
            ["", root + "/zdir:"]
    return "\n".join(lines) + "\n"

e1 = expect("/root/ldir", ["sfile1", "sfile2"])
e2 = expect("/root/ldir2", ["sfile%02d" % k for k in range(1, 21)])
print("h1_exact=%d b1_exact=%d h1_eq_b1=%d" %
      (h1 == e1, b1 == e1, h1 == b1))
print("h2_exact=%d b2_exact=%d h2_has_zdir=%d b2_has_zdir=%d" %
      (h2 == e2, b2 == e2, "/root/ldir2/zdir:" in h2,
       "/root/ldir2/zdir:" in b2))
ok = h1 == e1 and b1 == e1 and h1 == b1 and h2 == e2 and \
     "/root/ldir2/zdir:" in h2 and "/root/ldir2/zdir:" not in b2
sys.exit(0 if ok else 1)
PY
check $? "head == base == exact ldir transcript; head exact on ldir2 (zdir recursed) while base drops it"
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
if [ "$FAILED" = 0 ]; then echo "test-a21857-lsx-mame: PASS"; exit 0; fi
echo "test-a21857-lsx-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1

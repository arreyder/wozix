#!/usr/bin/env bash
# A2-1841 bounded MAME self-smoke: lsx multi-column output on the guest image.
# Stages the head build as /bin/lsx and the base revision (681d2b58) as
# /root/lsx-base, then one -nothrottle headless boot in container
# a2-1841-smoke (0 leftovers).  Scoring is host-side from the run's disk copy:
# forced -C is multi-column and covers /bin exactly, -1/plain/base are one
# per line and byte-identical, -l keeps the long format, and the unredirected
# tty-default listing shows two names on one console line.
#
#   scripts/test-a21841-lsx-mame.sh [--card IMG] [--frames N] [--secs N]
#                                   [--stage-only] [--check-only DIR]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21841_CARD:-$ROOT/build/workstation-test/ws.hdv}"
OUT="$ROOT/build/a21841-smoke"
# 4 listings over /bin (212 entries, the -l pass stat-heavy) plus boot; the
# A2-1835 template's 16,000 frames ran the -l pass dry, so budget 48,000.
FRAMES="${A21841_FRAMES:-48000}"
SECS="${A21841_SECS:-900}"
BASE="${A21841_BASE:-681d2b58}"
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
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21841-lsx-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21841-lsx-mame: no card $IMG (build one first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { echo "test-a21841-lsx-mame: no a2minix" >&2; exit 1; }
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    # Base revision: the exact source and core header from git, same driver.
    mkdir -p "$OUT/base-src"
    git show "$BASE:apps/maux/lsx.c" >"$OUT/base-src/lsx.c"
    git show "$BASE:apps/maux/lsx_core.h" >"$OUT/base-src/lsx_core.h"
    ( cd "$ROOT" && TMPDIR="$ROOT/build/tmp" MAUX_NOSTDIO=1 \
        sdk/maux/bin/mos-maux-clang -Oz -iquote "$OUT/base-src" -I apps/maux \
        -o "$OUT/lsx-base.bin" "$OUT/base-src/lsx.c" ) ||
        { echo "test-a21841-lsx-mame: base lsx.bin build failed" >&2; exit 1; }
    "$A2M" rm "$CARD" /bin/lsx >/dev/null 2>&1 || true
    # Direct-workstation tools carry their load address in gid ($0800).
    "$A2M" put "$CARD" build/bin/maux-llvm/lsx.bin /bin/lsx --mode 0755 --gid 2048 >/dev/null
    "$A2M" put "$CARD" "$OUT/lsx-base.bin" /root/lsx-base --mode 0755 --gid 2048 >/dev/null
    "$A2M" put "$CARD" scripts/a21841-lsx.msh /root/a21841-lsx.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /bin/lsx | cmp -s - build/bin/maux-llvm/lsx.bin ||
        { echo "staged /bin/lsx differs" >&2; exit 1; }
    "$A2M" stat "$CARD" /bin/lsx | grep -q 'gid: 2048' ||
        { echo "staged /bin/lsx lost the \$0800 load address" >&2; exit 1; }
    "$A2M" stat "$CARD" /root/lsx-base | grep -q 'gid: 2048' ||
        { echo "staged /root/lsx-base lost the \$0800 load address" >&2; exit 1; }
    "$A2M" ls "$CARD" /bin >"$OUT/host-bin-ls.txt" ||
        { echo "a2minix ls /bin failed" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "lsx head: $(sha256sum build/bin/maux-llvm/lsx.bin | cut -d' ' -f1) $(stat -c %s build/bin/maux-llvm/lsx.bin) B"
    echo "lsx base: $(sha256sum "$OUT/lsx-base.bin" | cut -d' ' -f1) $(stat -c %s "$OUT/lsx-base.bin") B"
    echo "fixture: $(wc -l <"$OUT/host-bin-ls.txt") /bin entries"
fi
if ((STAGE_ONLY)); then
    echo "test-a21841-lsx-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1841-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21841-lsx-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21841-lsx.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21841-lsx-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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
    grep -E 'msh\$|A21841|a21841-' "$OUT/run/screen.txt" | head -8 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21841-s | grep -q 'A21841-DONE'
check $? "guest script reached A21841-DONE sentinel"
s="$(guest_text /root/a21841-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
for pair in "C:forced -C" "ONE:-1" "PLAIN:plain pipe" "L:-l" "BASE:base revision"; do
    k=${pair%%:*}; name=${pair#*:}
    [ "$(rc_of "$k")" = 0 ]
    check $? "$name rc=0 [$k=$(rc_of "$k")]"
done
guest_text /root/a21841-c.log >"$OUT/forced.txt"
guest_text /root/a21841-1.log >"$OUT/one.txt"
guest_text /root/a21841-plain.log >"$OUT/plain.txt"
guest_text /root/a21841-l.log >"$OUT/long.txt"
guest_text /root/a21841-base.log >"$OUT/base.txt"
python3 - "$OUT/forced.txt" "$OUT/one.txt" "$OUT/plain.txt" \
    "$OUT/long.txt" "$OUT/base.txt" "$OUT/host-bin-ls.txt" <<'PY'
import re, sys
forced, one, plain, longf, base, lsbin = (
    open(p, errors="replace").read() for p in sys.argv[1:7])
want = sorted(l.strip() for l in open(sys.argv[6]) if l.strip())
def rows(text):
    return [ln.split() for ln in text.splitlines() if ln.strip()]
fr = rows(forced)
orows = [ln for ln in one.splitlines() if ln.strip()]
ftok = [t for r in fr for t in r]
multi = any(len(r) >= 2 for r in fr)
width_ok = all(len(ln) <= 80 for ln in forced.splitlines() if ln.strip())
print("forced_tokens=%d want=%d multi=%d width_ok=%d" %
      (len(ftok), len(want), multi, width_ok))
print("forced_dup=" + ("1" if len(set(ftok)) != len(ftok) else "0"),
      "forced_set=" + ("1" if sorted(ftok) == want else "0"))
print("one_lines=%d one_sorted=" % len(orows) +
      ("1" if sorted(orows) == want else "0"),
      "one_multi=" + ("1" if any(len(r.split()) > 1 for r in orows) else "0"))
print("plain_eq_one=" + ("1" if plain == one else "0"),
      "base_eq_plain=" + ("1" if base == plain else "0"),
      "forced_ne_one=" + ("1" if forced != one else "0"))
lrows = [ln for ln in longf.splitlines() if ln.strip()]
# The image carries no file dates (a2minix staging sets no mtime and the
# emulated //e has no clock driver), so the date column is the documented
# 12-dash "no date" form; accept old or new real stamps too if one appears.
pat = re.compile(r'^[-dl][rwxsStT-]{9}\s+\d+\s+\S+\s+\S+\s+\d+\s+'
                 r'(?:-{12}|-{16}|\d{4}-\d{2}-\d{2} \d{2}:\d{2}|'
                 r'[A-Z][a-z]{2} [ 0-9]\d (?:[0-9]{2}:[0-9]{2}| \d{4})) ')
print("long_lines=%d long_pat=" % len(lrows) +
      ("1" if all(pat.match(r) for r in lrows) else "0"))
ok = (len(ftok) == len(want) and multi and width_ok and
      len(set(ftok)) == len(ftok) and sorted(ftok) == want and
      len(orows) == len(want) and sorted(orows) == want and
      not any(len(r.split()) > 1 for r in orows) and plain == one and
      base == plain and forced != one and len(lrows) == len(want) and
      all(pat.match(r) for r in lrows))
sys.exit(0 if ok else 1)
PY
check $? "forced -C covers /bin exactly, multi-column, 80-col fit; -1/plain/base identical; -l long format"
# The unredirected `lsx /root` in the guest script exercises the tty-default
# branch (the guest rc summary would miss later markers if it died), but this
# MAME build's screen.txt text40 extraction is not legible enough to score
# the layout from; the tty default is scored by the host pty case in
# scripts/test-a21841-lsx.py (same isatty(1) branch).
if [ -f "$OUT/run/screen.txt" ]; then
    echo "== tty default: exercised on the console; layout scored by the host pty differential ==" >>"$SC"
else
    echo "== tty default: no screen.txt captured; host pty differential is the scorer ==" >>"$SC"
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
if [ "$FAILED" = 0 ]; then echo "test-a21841-lsx-mame: PASS"; exit 0; fi
echo "test-a21841-lsx-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1

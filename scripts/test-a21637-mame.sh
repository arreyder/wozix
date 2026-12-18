#!/usr/bin/env bash
# test-a21637-mame.sh -- A2-1637: one bounded, headless MAME boot of the
# timezone candidate card, as the HOST worker's optional self-smoke.
# agent-6 owns the independent qualification; this is a smoke, not a gate.
#
# The card is a *copy* of --image with /root/a21637.msh staged on it; the guest
# script writes every check's output and exit code to /root/a21637.log, so the
# checks never scrape the screen: the HOST reads the log off the booted volume
# with a2minix.
#
#   settime 2026-06-15 12:00:00 -> a known UTC instant (no RTC in the machine)
#   date / date -u              -> 12:00 UTC by default (/etc/timezone)
#   tzset / tzset -q / tzset CST6CDT -> show, validate, write
#   date / date +FORMAT         -> 06:00 CDT, %Z/%z
#   ls -l /bin/date             -> the -l stamp follows TZ (CST vs +02:00)
#   TZ=+02:00 / unset TZ        -> env wins, then /etc/timezone again
#   tzset -q not_a_zone         -> exit 2
#
# usage: test-a21637-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--image PATH] [--frames N] [--wall SECS] [--keys-wait FRAMES]
#
# --check-only re-runs the checks against the retained run under --out and
# spends no MAME boot, so a check fix never costs one.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG=${A21637_IMG:-$ROOT/build/workstation-test/ws.hdv}
OUT="$ROOT/build/a21637-mame"
STAGE=0
CHECK_ONLY=0
FRAMES=14000
WALL=900
KEYS_WAIT=2400
while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE=1; shift ;;
        --check-only) CHECK_ONLY=1; shift ;;
        --out) OUT=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        --frames) FRAMES=$2; shift 2 ;;
        --wall) WALL=$2; shift 2 ;;
        --keys-wait) KEYS_WAIT=$2; shift 2 ;;
        *) echo "usage: $0 [--stage-only] [--check-only] [--out DIR] [--image PATH] [--frames N] [--wall SECS] [--keys-wait FRAMES]" >&2; exit 2 ;;
    esac
done
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a21637-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
[ -f "$IMG" ] || { echo "test-a21637-mame: no image $IMG" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { mkdir -p "$(dirname "$A2M")"; GOFLAGS=-buildvcs=false go build -o "$A2M" ./cmd/a2minix; }

romsrc=""
for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
    [ -d "$c/apple2ee" ] && { romsrc=$c; break; }
done
[ -n "$romsrc" ] || { echo "test-a21637-mame: no MAME ROMs (apple2ee) found" >&2; exit 1; }
if [ ! -d "$OUT/roms/mame/apple2ee" ] || ! cmp -s "$romsrc/apple2ee"/*.chr "$OUT/roms/mame/apple2ee"/*.chr 2>/dev/null; then
    mkdir -p "$OUT/roms"
    rm -rf "$OUT/roms/mame"
    cp -a "$romsrc" "$OUT/roms/mame"
fi
export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"

say() { printf '%s\n' "$@"; }

stage() {
    local dir="$OUT/boot"
    mkdir -p "$dir"
    cp "$IMG" "$dir/card.hdv"
    "$A2M" put "$dir/card.hdv" "$ROOT/scripts/a21637-smoke.msh" /root/t.msh --mode 0755 >/dev/null
    "$A2M" cat "$dir/card.hdv" /root/t.msh | grep -q A21637-DONE ||
        { echo "  staged script unreadable"; return 1; }
    # A2-1637: run the script from /etc/rc instead of typing it.  The sim's
    # natkeyboard dropped characters from the typed command on a loaded host
    # (the guest's 1-byte keyboard buffer loses keys while msh is busy);
    # prepending one maux-text line to the staged /etc/rc copy is
    # deterministic and still exercises the image's own /bin tools.
    "$A2M" cat "$dir/card.hdv" /etc/rc > "$dir/rc.orig"
    python3 - "$dir/rc.orig" "$dir/rc.new" <<'PYRC'
import sys
data = open(sys.argv[1], "rb").read()
line = b"msh /root/t.msh\n"   # the workstation /etc/rc is plain ASCII
open(sys.argv[2], "wb").write(line + data)
PYRC
    "$A2M" rm "$dir/card.hdv" /etc/rc >/dev/null
    "$A2M" put "$dir/card.hdv" "$dir/rc.new" /etc/rc --mode 0755 >/dev/null
    "$A2M" cat "$dir/card.hdv" /etc/rc | grep -q "msh /root/t.msh" ||
        { echo "  staged /etc/rc hook unreadable"; return 1; }
    say "  image $(stat -c %s "$IMG") B sha256 $(sha256sum "$IMG" | cut -d' ' -f1)"
    say "  staged $dir/card.hdv"
}

run() {
    local dir="$OUT/boot"
    local k=""
    # The guest script runs from /etc/rc (see stage()); the keys only make
    # sure a console exists if the hook somehow does not fire.
    k+=$'\r{w:600}'

    local args=(-i "$dir/card.hdv" -o "$dir/run" -p target -d apple2ee
                -n a2-1637-smoke -f "$FRAMES" -t "$WALL"
                -e A2_CAPS=off -e "A2_KEY_DELAY=${A21637_KEY_DELAY:-1200}" -e "A2_KEYS=$k")
    printf 'MAME_ROMPATH=%q scripts/emu-run.sh' "$MAME_ROMPATH" > "$dir/run.cmd.txt"
    printf ' %q' "${args[@]}" >> "$dir/run.cmd.txt"; printf '\n' >> "$dir/run.cmd.txt"
    say "== A2-1637 smoke boot (container a2-1637-smoke) =="
    scripts/emu-run.sh "${args[@]}" > "$dir/runner.log" 2>&1
    local rc=$?
    docker rm -f a2-1637-smoke >/dev/null 2>&1 || true
    echo "  emu-run rc=$rc -> $dir/run/result.json"
    extract || return 1
    return $rc
}

extract() {
    local dir="$OUT/boot"
    [ -f "$dir/run/disk.hdv" ] || { echo "  no booted disk"; return 1; }
    # the guest's console writes carry the //e's high bit; keep the raw bytes
    # and hand the checks a 7-bit copy (one byte in, one byte out).
    "$A2M" cat "$dir/run/disk.hdv" /root/a21637.log > "$dir/guest.raw" 2> "$dir/guest.log.err" || true
    python3 -c 'import sys; d = bytes(b & 0x7f for b in open(sys.argv[1], "rb").read()); sys.stdout.buffer.write(d.replace(b"\r\n", b"\n").replace(b"\r", b"\n"))' \
        "$dir/guest.raw" > "$dir/guest.log" 2>/dev/null || true
    if command -v fsck.minix >/dev/null 2>&1; then
        fsck.minix -f "$dir/run/disk.hdv" > "$dir/fsck-minix.log" 2>&1 || true
    fi
    "$A2M" fsck "$dir/run/disk.hdv" > "$dir/a2minix-fsck.log" 2>&1 || true
    return 0
}

check() {
    local dir="$OUT/boot"
    local log="$dir/guest.log"
    local failed=0
    [ -s "$log" ] || { say "  guest log missing/empty ($log)"; return 1; }
    mklog() { say "  ok  $1"; }
    bad() { say "  BAD $1"; failed=1; }
    grep -q '^A21637-DONE$' "$log" || bad "guest script did not finish"
    grep -q '^A21637-SETTIME-RC=0' "$log" || bad "settime rc"
    grep -q '^2026-06-15 12:00 UTC$' "$log" || bad "date (UTC default) exact line"
    grep -q '^A21637-DATE-UTC-RC=0' "$log" || bad "date rc"
    grep -q '^2026-06-15 12:00 UTC$' "$log" || bad "date -u exact line"
    grep -q '^A21637-DATEU-RC=0' "$log" || bad "date -u rc"
    grep -q 'effective:     UTC (from /etc/timezone)' "$log" || bad "tzset effective zone"
    grep -q '^A21637-TZSET-RC=0' "$log" || bad "tzset rc"
    grep -q '^A21637-TZSETQ-RC=0' "$log" || bad "tzset -q valid spec rc"
    grep -q '^/etc/timezone: CST6CDT$' "$log" || bad "tzset set output"
    grep -q '^now:           2026-06-15 07:00:00 CDT (UTC-05:00)$' "$log" || bad "tzset now line (CDT)"
    grep -q '^A21637-TZSETW-RC=0' "$log" || bad "tzset set rc"
    grep -q '^2026-06-15 07:00 CDT$' "$log" || bad "date local (CDT) exact line"
    grep -q '^2026-06-15_07:00_CDT_-0500$' "$log" || bad "date +FORMAT with %Z %z"
    grep -q '^A21637-DATEFMT-RC=0' "$log" || bad "date +FORMAT rc"
    grep -q '^A21637-LSL-CST-RC=0' "$log" || bad "ls -l rc (CST)"
    grep -q '^12:00_UTC$' "$log" || bad "date UTC after tzset UTC"
    grep -q '^A21637-DATE-UTC2-RC=0' "$log" || bad "date UTC2 rc"
    grep -q '^14:00_UTC$' "$log" || bad "date with TZ=+02:00 (env wins)"
    grep -q '^A21637-DATE-ENV-RC=0' "$log" || bad "date env rc"
    grep -q '^A21637-LSL-ENV-RC=0' "$log" || bad "ls -l rc (+02:00)"
    grep -q '^12:00_UTC$' "$log" || bad "date after unset TZ (file again)"
    grep -q '^A21637-TZSET-BAD-RC=2' "$log" || bad "tzset rejects a bad spec"
    grep -q '^A21637-TZSET-H-RC=0' "$log" || bad "tzset -h rc"
    grep -q '^A21637-DATE-H-RC=0' "$log" || bad "date -h rc"
    grep -q '^2026-06-15_12:00_UTC_+0000$' "$log" || bad "final date +FORMAT"
    grep -q '^A21637-DATEFMT2-RC=0' "$log" || bad "final date rc"
    # The two ls -l stamps are the same file in CST and in +02:00: 7 h apart.
    local l1 l2 t1 t2
    l1=$(grep -E '^[-rwx].* [0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2} /root/tzfile$' "$log" | sed -n 1p)
    l2=$(grep -E '^[-rwx].* [0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2} /root/tzfile$' "$log" | sed -n 2p)
    if [ -n "$l1" ] && [ -n "$l2" ]; then
        t1=$(date -d "$(printf '%s\n' "$l1" | grep -oE '[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}')" +%s)
        t2=$(date -d "$(printf '%s\n' "$l2" | grep -oE '[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}')" +%s)
        if [ $((t2 - t1)) -eq 25200 ]; then
            mklog "ls -l stamp shifts by 7 h between CST and +02:00 ($l1 / $l2)"
        else
            bad "ls -l stamp shift: $l1 / $l2"
        fi
    else
        bad "ls -l date lines not found"
    fi
    if [ "$failed" = 0 ]; then mklog "A2-1637 smoke: all checks passed"; fi
    return $failed
}

if [ "$CHECK_ONLY" = 1 ]; then
    extract && check && say "test-a21637-mame: PASS (0 boots)" && exit 0
    say "test-a21637-mame: FAIL (0 boots)"
    exit 1
fi
stage || exit 1
[ "$STAGE" = 1 ] && { say "test-a21637-mame: staged only (0 boots)"; exit 0; }
run || { say "test-a21637-mame: run failed"; exit 1; }
say "== checks =="
if check; then
    say "  fsck: $(tail -1 "$OUT/boot/a2minix-fsck.log" 2>/dev/null || echo n/a)"
    say "test-a21637-mame: PASS (MAME runs: 1)"
else
    say "test-a21637-mame: FAIL (MAME runs: 1)"
    exit 1
fi

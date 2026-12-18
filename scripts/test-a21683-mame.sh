#!/usr/bin/env bash
# test-a21683-mame.sh -- A2-1683: one bounded, headless MAME boot of the
# workstation image with /bin/fpgabench and /bin/crc32 staged, as the HOST
# worker's optional self-smoke.  agent-6 owns the independent qualification.
#
# The image is a *copy* of --image with /root/a21683.msh staged on it; the
# guest script runs the tools and appends each check's exit code and output
# to /root/a21683.log, so the checks never scrape the screen: the HOST
# reads the log off the booted volume with a2minix.
#
# With no A2FPGA card in MAME the SDK must probe both engines absent and
# take the identical 65C02 software fallback, and /bin/crc32 must print the
# standard IEEE CRC-32 -- the HOST recomputes the expected value with
# Python's zlib.crc32 over the same staged binary.
#
# usage: test-a21683-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--image PATH] [--frames N] [--wall SECS] [--keys-wait FRAMES]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG=${A21683_IMG:-$ROOT/build/disks/maux-direct-workstation.hdv}
OUT="$ROOT/build/a21683-mame"
STAGE=0
CHECK_ONLY=0
FRAMES=15000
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
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a21683-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
[ -f "$IMG" ] || { echo "test-a21683-mame: no image $IMG" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { mkdir -p "$(dirname "$A2M")"; GOFLAGS=-buildvcs=false go build -o "$A2M" ./cmd/a2minix; }

romsrc=""
for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
    [ -d "$c/apple2ee" ] && { romsrc=$c; break; }
done
[ -n "$romsrc" ] || { echo "test-a21683-mame: no MAME ROMs (apple2ee) found" >&2; exit 1; }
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
    "$A2M" put "$dir/card.hdv" "$ROOT/scripts/a21683-smoke.msh" /root/a21683.msh --mode 0755 >/dev/null
    "$A2M" cat "$dir/card.hdv" /root/a21683.msh | grep -q A21683-DONE ||
        { echo "  staged script unreadable"; return 1; }
    say "  image $(stat -c %s "$IMG") B sha256 $(sha256sum "$IMG" | cut -d' ' -f1)"
    say "  staged $dir/card.hdv"
}

run() {
    local dir="$OUT/boot"
    local k=""
    k+=$'\r{w:600}\r{w:600}'
    k+=$'msh /root/a21683.msh\r{w:'"$KEYS_WAIT"'}'
    local args=(-i "$dir/card.hdv" -o "$dir/run" -p target -d apple2ee
                -n a2-1683-smoke -f "$FRAMES" -t "$WALL"
                -e A2_CAPS=off -e A2_KEY_DELAY=600 -e "A2_KEYS=$k")
    printf 'MAME_ROMPATH=%q scripts/emu-run.sh' "$MAME_ROMPATH" > "$dir/run.cmd.txt"
    printf ' %q' "${args[@]}" >> "$dir/run.cmd.txt"; printf '\n' >> "$dir/run.cmd.txt"
    say "== A2-1683 smoke boot (container a2-1683-smoke) =="
    scripts/emu-run.sh "${args[@]}" > "$dir/runner.log" 2>&1
    local rc=$?
    docker rm -f a2-1683-smoke >/dev/null 2>&1 || true
    echo "  emu-run rc=$rc -> $dir/run/result.json"
    extract || return 1
    return $rc
}

extract() {
    local dir="$OUT/boot"
    [ -f "$dir/run/disk.hdv" ] || { echo "  no booted disk"; return 1; }
    "$A2M" cat "$dir/run/disk.hdv" /root/a21683.log > "$dir/guest.raw" 2> "$dir/guest.log.err" || true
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
    local expect_crc expect_size
    [ -s "$log" ] || { say "  guest log missing/empty ($log)"; return 1; }
    expect_crc=$(python3 -c "import zlib; print('%08x' % zlib.crc32(open('$ROOT/build/bin/maux-llvm/fpgabench.bin','rb').read()))")
    expect_size=$(stat -c %s "$ROOT/build/bin/maux-llvm/fpgabench.bin")
    mklog() { say "  ok  $1"; }
    bad() { say "  BAD $1"; failed=1; }
    grep -q '^A21683-DONE$' "$log" || bad "guest script did not finish"
    grep -q 'A21683-HELP-RC=0' "$log" || bad "fpgabench -h rc"
    grep -q 'usage: fpgabench' "$log" || bad "-h usage line"
    grep -q 'A21683-STATUS-RC=0' "$log" || bad "fpgabench --status rc"
    grep -q 'bulkio=absent' "$log" || bad "--status: bulkio absent"
    grep -q 'reducer=absent' "$log" || bad "--status: reducer absent"
    grep -q 'A21683-VERIFY-RC=0' "$log" || bad "fpgabench --verify --no-offload rc"
    grep -q 'verify: result=PASS' "$log" || bad "--verify PASS"
    grep -q 'A21683-CRC32-RC=0' "$log" || bad "crc32 rc"
    grep -q "^$expect_crc " "$log" || bad "crc32 value (want $expect_crc)"
    grep -q "^$expect_crc $expect_size /bin/fpgabench$" "$log" || bad "crc32 line (want $expect_crc $expect_size /bin/fpgabench)"
    grep -q 'A21683-CRC32N-RC=0' "$log" || bad "crc32 --no-offload rc"
    grep -q 'A21683-CRC32H-RC=0' "$log" || bad "crc32 -h rc"
    if [ "$failed" = 0 ]; then mklog "A2-1683 smoke: all checks passed"; fi
    return $failed
}

if [ "$CHECK_ONLY" = 1 ]; then
    extract && check && say "test-a21683-mame: PASS (0 boots)" && exit 0
    say "test-a21683-mame: FAIL (0 boots)"
    exit 1
fi
stage || exit 1
[ "$STAGE" = 1 ] && { say "test-a21683-mame: staged only (0 boots)"; exit 0; }
run || { say "test-a21683-mame: run failed"; exit 1; }
say "== checks =="
if check; then
    say "  fsck: $(tail -1 "$OUT/boot/a2minix-fsck.log" 2>/dev/null || echo n/a)"
    say "test-a21683-mame: PASS (MAME runs: 1)"
else
    say "test-a21683-mame: FAIL (MAME runs: 1)"
    exit 1
fi

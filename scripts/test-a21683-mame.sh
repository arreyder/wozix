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
. "$ROOT/scripts/lib/mame-smoke.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG=${A21683_IMG:-$ROOT/build/disks/maux-direct-workstation.hdv}
OUT="$ROOT/build/a21683-mame"
CONTAINER=${A21683_SMOKE_CONTAINER:-a2-1683-smoke}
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
say() { printf '%s\n' "$@"; }

stage() {
    mame_smoke_stage "$IMG" "$ROOT/scripts/a21683-smoke.msh" a21683.msh || return 1
    say "  image $(stat -c %s "$IMG") B sha256 $(sha256sum "$IMG" | cut -d' ' -f1)"
    say "  staged $MS_DIR/card.hdv"
}

run() {
    mame_smoke_run "$CONTAINER" /root/a21683.msh "$FRAMES" "$WALL" "$KEYS_WAIT" || return 1
    mame_smoke_extract a21683.log || return 1
    return 0
}

extract() {
    mame_smoke_extract a21683.log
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

# init is cheap when cached and is required for --check-only too (it
# resolves a2minix and MS_DIR); it does not boot anything.
mame_smoke_init "$OUT" || exit 1

if [ "$CHECK_ONLY" = 1 ]; then
    mame_smoke_extract a21683.log && check &&
        say "test-a21683-mame: PASS (0 boots)" && exit 0
    say "test-a21683-mame: FAIL (0 boots)"
    exit 1
fi
stage || exit 1
[ "$STAGE" = 1 ] && { say "test-a21683-mame: staged only (0 boots)"; exit 0; }
run || { say "test-a21683-mame: run failed"; exit 1; }
say "== checks =="
if check; then
    say "  fsck: $(tail -1 "$MS_DIR/a2minix-fsck.log" 2>/dev/null || echo n/a)"
    say "test-a21683-mame: PASS (MAME runs: 1)"
else
    say "test-a21683-mame: FAIL (MAME runs: 1)"
    exit 1
fi

#!/usr/bin/env bash
# test-a21889-mame.sh -- A2-1889/A2-1881: one bounded, headless MAME boot
# of the workstation image with /bin/a2proactive staged, as the HOST
# worker's optional self-smoke.  agent-6 owns the independent
# qualification; this is a smoke, not a gate.
#
# A2-1881: the staging/boot/extract mechanics live in the shared helper
# scripts/lib/mame-smoke.sh (factored from the A2-1889 one-boot pattern);
# this script keeps only the A2-1889 options and checks.
#
# The image is a *copy* of --image with the guest script staged on it; the
# guest script runs the tool and appends each check's exit code and output
# to /root/a21889.log, so the checks never scrape the screen: the HOST
# reads the log off the booted volume with a2minix.
#
# With no A2FPGA card in MAME the SDK must probe the engine absent and
# take the identical 65C02 software fallback:
#   a2proactive --help          -> exit 0, usage printed
#   a2proactive --self-test     -> exit 0, SELFTEST PASS, via_hw=0
#   a2proactive --counters      -> exit 0, req=4106, card absent, n/a
#   a2proactive --bench 4       -> exit 0, BENCH PASS, via_hw=0
#
# usage: test-a21889-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--image PATH] [--frames N] [--wall SECS] [--keys-wait FRAMES]
#
# --check-only re-runs the checks against the retained run under --out and
# spends no MAME boot, so a check fix never costs one.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/mame-smoke.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG=${A21889_IMG:-$ROOT/build/disks/maux-direct-workstation.hdv}
OUT="$ROOT/build/a21889-mame"
CONTAINER=${A21889_SMOKE_CONTAINER:-a2-1889-smoke}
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
[ -f "$IMG" ] || { echo "test-a21889-mame: no image $IMG" >&2; exit 1; }

say() { printf '%s\n' "$@"; }

stage() {
    mame_smoke_stage "$IMG" "$ROOT/scripts/a21889-smoke.msh" a21889.msh ||
        return 1
    say "  image $(stat -c %s "$IMG") B sha256 $(sha256sum "$IMG" | cut -d' ' -f1)"
    say "  staged $MS_DIR/card.hdv"
}

run() {
    mame_smoke_run "$CONTAINER" /root/a21889.msh "$FRAMES" "$WALL" "$KEYS_WAIT" || return 1
    extract || return 1
    return 0
}

extract() {
    mame_smoke_extract a21889.log
}

check() {
    local log="$MS_DIR/guest.log"
    local failed=0
    [ -s "$log" ] || { say "  guest log missing/empty ($log)"; return 1; }
    mklog() { say "  ok  $1"; }
    bad() { say "  BAD $1"; failed=1; }
    grep -q '^A21889-DONE$' "$log" || bad "guest script did not finish"
    grep -q 'A21889-HELP-RC=0' "$log" || bad "a2proactive -h rc"
    grep -q 'usage: a2proactive' "$log" || bad "-h usage line"
    grep -q 'A21889-SELFTEST-RC=0' "$log" || bad "a2proactive --self-test rc"
    grep -q 'SELFTEST PASS' "$log" || bad "--self-test PASS"
    grep -q 'via_hw=0' "$log" || bad "fail-closed software path (via_hw=0)"
    grep -q 'crc=78825239' "$log" || bad "pattern-a crc"
    grep -q 'A21889-COUNTERS-RC=0' "$log" || bad "a2proactive --counters rc"
    grep -q 'counters req=4106' "$log" || bad "--counters req=4106"
    grep -q 'card absent' "$log" || bad "card-absent notice"
    grep -q 'A21889-BENCH-RC=0' "$log" || bad "a2proactive --bench rc"
    grep -q 'BENCH PASS' "$log" || bad "--bench PASS"
    if [ "$failed" = 0 ]; then mklog "A2-1889 smoke: all checks passed"; fi
    return $failed
}

# init is cheap when cached and is required for --check-only too (it
# resolves a2minix and MS_DIR); it does not boot anything.
mame_smoke_init "$OUT" || exit 1

if [ "$CHECK_ONLY" = 1 ]; then
    mame_smoke_extract a21889.log && check &&
        say "test-a21889-mame: PASS (0 boots)" && exit 0
    say "test-a21889-mame: FAIL (0 boots)"
    exit 1
fi
stage || exit 1
[ "$STAGE" = 1 ] && { say "test-a21889-mame: staged only (0 boots)"; exit 0; }
run || { say "test-a21889-mame: run failed"; exit 1; }
say "== checks =="
if check; then
    say "  fsck: $(tail -1 "$MS_DIR/a2minix-fsck.log" 2>/dev/null || echo n/a)"
    say "test-a21889-mame: PASS (MAME runs: 1)"
else
    say "test-a21889-mame: FAIL (MAME runs: 1)"
    exit 1
fi

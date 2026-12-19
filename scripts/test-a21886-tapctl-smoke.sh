#!/bin/sh
# A2-1886: one-boot headless MAME smoke for the a2tapctl 65C02 CLI.
# Stages /bin/a2tapctl on a stock workstation card (no A2FPGA present) and
# asserts the fail-closed "no card" path plus usage output, read off the
# booted volume (never scraped from the screen). --check-only re-verifies
# without a boot.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/mame-smoke.sh"
OUT="$ROOT/build/a21886-smoke"
BIN=build/tools/a2tapctl.bin
CARD=${A21886_CARD:-~/wozix/worktrees/a2-1820/build/workstation-test/ws.hdv}
CHECK_ONLY=0
[ "${1:-}" = "--check-only" ] && CHECK_ONLY=1

mame_smoke_init "$OUT"
if [ "$CHECK_ONLY" -eq 0 ]; then
    [ -f "$BIN" ] || { echo "smoke: $BIN missing (link a2tapctl first)" >&2; exit 2; }
    [ -f "$CARD" ] || { echo "smoke: card $CARD missing" >&2; exit 2; }
    mame_smoke_stage "$CARD" scripts/a21886-tapctl.msh a21886-smoke.msh
    "$MS_A2MINIX" rm "$MS_DIR/card.hdv" /bin/a2tapctl 2>/dev/null || true
    "$MS_A2MINIX" put "$MS_DIR/card.hdv" "$BIN" /bin/a2tapctl --mode 0755 --gid 2048 >/dev/null
    "$MS_A2MINIX" stat "$MS_DIR/card.hdv" /bin/a2tapctl | grep -q 'gid: 2048' \
        || { echo "smoke: staged binary gid != 2048" >&2; exit 1; }
    mame_smoke_run a2-1886-smoke /root/a21886-smoke.msh 16000 420 4000
    mame_smoke_extract a21886-smoke.log
fi

LOG="$MS_DIR/guest.log"
fail=0
for pat in 'A21886-BEGIN' 'no A2FPGA tap card' 'rc=4' 'usage: a2tapctl' 'A21886-DONE'; do
    if ! grep -q -- "$pat" "$LOG" 2>/dev/null; then
        echo "smoke: FAIL missing '$pat'"
        fail=1
    fi
done
if [ "$fail" -ne 0 ]; then
    echo "a21886-tapctl-smoke: FAIL (see $LOG)"
    exit 1
fi
echo "a21886-tapctl-smoke: PASS (fail-closed no-card on stock slot 4; $(grep -c '^' "$LOG") log lines)"

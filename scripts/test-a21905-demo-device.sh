#!/bin/sh
# A2-2009: HOST regression for demo-weekend-wpu.py --device mode.
#
# The first real-silicon run exposed two bugs in the --device path:
# print_table() crashed with KeyError 'steps' (leg_swap_device() returned no
# steps/caps) and the leg was tagged HOST.  This test drives the same full
# module-swap choreography over a *mock PTY* slave created by
# host_cdc_daemon (the host twin of pico/main.c) and proves:
#
#   1. --device <pty> table mode passes and labels the leg PHYSICAL;
#   2. --device <pty> --json mode reports swap.tag == PHYSICAL with real
#      steps/caps and report.ok == true;
#   3. the canonical --check self-test still passes twice byte-identically
#      (the BUILD leg is skipped with --skip-build: DEMO-SKIP).
#
#   scripts/test-a21905-demo-device.sh
#
# HOST-only: no real /dev/ttyACM*, no MAME, no os/ bytes, no flashing.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# The lab's a2emu65 lives next to the checkout (worktrees/<id>/../tools or
# the main checkout's ../tools); use it when present, else rely on PATH.
if [ -x "$ROOT/../tools/a2emu65" ]; then
    PATH="$ROOT/../tools:$PATH"
    export PATH
fi
command -v a2emu65 >/dev/null 2>&1 || {
    echo "test-a21905-demo-device: a2emu65 not found (add ../tools to PATH)" >&2
    exit 2
}
[ -x "$ROOT/toolchains/.install/cc65/bin/ca65" ] || {
    echo "test-a21905-demo-device: cc65 toolchain missing; run" \
         "tools/a2-seed-worktree" >&2
    exit 2
}

CC=${CC:-cc}
T=$(mktemp -d "${TMPDIR:-/tmp}/a21905-device.XXXXXX")
DPID=""
cleanup() {
    if [ -n "$DPID" ]; then kill "$DPID" 2>/dev/null || true; fi
    rm -rf "$T"
}
trap cleanup EXIT

RP=firmware/wpu-rp2350
RT=firmware/wpu-runtime
echo "== build host_cdc_daemon (mock PTY twin) =="
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -I "$RP/include" -I "$RT/include" \
    -o "$T/daemon" \
    "$RP/tests/host_cdc_daemon.c" "$RP/src/wpu_crc.c" "$RP/src/wpu_ring.c" \
    "$RP/src/wpu_proto.c" "$RP/src/wpu_board_a2pico2.c" \
    "$RP/src/wpu_board_cogs.c" "$RP/src/wpu_board_cogs_open.c" \
    "$RP/src/wpu_usb_cdc.c" "$RT/src/wpu_verify.c" "$RT/src/wpu_vm.c" \
    "$RT/src/wpu_rp2350_bridge.c"

# Start one mock twin and echo its PTY slave path (empty on failure).
start_daemon() {
    : > "$T/daemon.out"
    "$T/daemon" pty --seconds 600 > "$T/daemon.out" 2>&1 &
    DPID=$!
    i=0
    while [ "$i" -lt 300 ]; do
        if grep -q '^PTY ' "$T/daemon.out" 2>/dev/null &&
           grep -q '^READY' "$T/daemon.out" 2>/dev/null; then
            break
        fi
        i=$((i + 1))
        sleep 0.1
    done
    sed -n 's/^PTY //p' "$T/daemon.out" | head -1
}

stop_daemon() {
    if [ -n "$DPID" ]; then
        kill "$DPID" 2>/dev/null || true
        wait "$DPID" 2>/dev/null || true
        DPID=""
    fi
}

echo "== [1/3] --device table mode (no KeyError, PHYSICAL header) =="
PTY=$(start_daemon)
[ -n "$PTY" ] || {
    echo "FAIL: daemon printed no PTY; output head:"; head -5 "$T/daemon.out"
    exit 1
}
echo "  mock device: $PTY"
if ! python3 scripts/demo-weekend-wpu.py --device "$PTY" --skip-build \
        > "$T/table.log" 2>&1; then
    echo "FAIL: table-mode --device exited nonzero"; tail -20 "$T/table.log"
    exit 1
fi
if grep -q 'Traceback' "$T/table.log"; then
    echo "FAIL: traceback in table mode"; tail -20 "$T/table.log"; exit 1
fi
grep -qF "[4] live module swap over the physical /dev/ttyACM* link  [PHYSICAL]" \
    "$T/table.log" || {
    echo "FAIL: PHYSICAL section header missing"; grep '^\[4\]' "$T/table.log"
    exit 1
}
grep -qF 'CDC stats: n/a (external device)' "$T/table.log" || {
    echo "FAIL: honest device stats line missing"; exit 1
}
stop_daemon

echo "== [2/3] --device --json mode (tag PHYSICAL, steps/caps recorded) =="
PTY=$(start_daemon)
[ -n "$PTY" ] || { echo "FAIL: daemon printed no PTY"; exit 1; }
if ! python3 scripts/demo-weekend-wpu.py --device "$PTY" --skip-build --json \
        > "$T/json.log" 2>&1; then
    echo "FAIL: json-mode --device exited nonzero"; tail -20 "$T/json.log"
    exit 1
fi
head -1 "$T/json.log" | python3 -c '
import json, sys
d = json.load(sys.stdin)
s = d["swap"]
assert d["ok"] is True, "report.ok"
assert s["tag"] == "PHYSICAL", s["tag"]
assert s["mode"] == "device", s["mode"]
assert s["steps"] >= 15, "steps %r" % s["steps"]
assert s["caps"]["slot"] == 5, s["caps"]
assert s["caps"]["caps_bits"], s["caps"]
'
echo "  swap.tag=PHYSICAL steps>=15 caps.slot=5 ok=true"
stop_daemon

echo "== [3/3] --check twice, byte-identical =="
python3 scripts/demo-weekend-wpu.py --check --skip-build > "$T/check1.log" 2>&1
python3 scripts/demo-weekend-wpu.py --check --skip-build > "$T/check2.log" 2>&1
if ! cmp -s "$T/check1.log" "$T/check2.log"; then
    echo "FAIL: --check runs differ"; diff "$T/check1.log" "$T/check2.log" | head
    exit 1
fi
grep -q 'demo-weekend-wpu: PASS' "$T/check2.log" || {
    echo "FAIL: --check did not PASS"; tail -5 "$T/check2.log"; exit 1
}
echo "  check sha256=$(sha256sum "$T/check1.log" | cut -d' ' -f1)"

echo "test-a21905-demo-device: PASS"

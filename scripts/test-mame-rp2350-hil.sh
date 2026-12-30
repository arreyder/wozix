#!/usr/bin/env bash
# A2-2020: MAME <-> RP2350 HIL Phase P2 runner.
#
# One bounded headless -nothrottle MAME boot (apple2ee, -sl6 "", --network
# none, container a2-2020-hil). 65C02 guest code planted by
# emulator/mame/wpuhil-p2.lua drives slot 6 $C0E0-$C0EF through the Lua tap to
# cmd/a2wpuhil on the host. The bridge is the only process that opens the
# backend; the container only gets the FIFO directory (no --device).
#
#   scripts/test-mame-rp2350-hil.sh [--out DIR]                    # mock: host_cdc_daemon PTY twin
#   scripts/test-mame-rp2350-hil.sh --device /dev/ttyACM0 [--out DIR]   # owner-authorized HIL
#   scripts/test-mame-rp2350-hil.sh --preflight-only [--device D]  # HOST socket preflight, no MAME
#
# The live device mode never flashes, never selects 1200 baud and never opens
# /dev/ttyUSB*; a2wpuhil refuses anything but /dev/ttyACM* (CheckDevicePath).
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
DEVICE=""
OUT=""
PREFLIGHT_ONLY=0
NAME="${A2_HIL_CONTAINER:-a2-2020-hil}"
LOCK="${A2_HIL_LOCK:-$(dirname "$(dirname "$ROOT")")/[internal-coordination]}"
while [ $# -gt 0 ]; do
    case "$1" in
    --device) DEVICE=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --preflight-only) PREFLIGHT_ONLY=1; shift ;;
    *) echo "usage: $0 [--device /dev/ttyACMn] [--out DIR] [--preflight-only]" >&2; exit 2 ;;
    esac
done
MODE=mock; [ -n "$DEVICE" ] && MODE=hil
case "$DEVICE" in ""|/dev/ttyACM*) ;; *) echo "refusing device $DEVICE (only /dev/ttyACM*)" >&2; exit 2 ;; esac
OUT=${OUT:-$ROOT/build/a22020-hil-$MODE}
export TMPDIR="$ROOT/.tmp" GOTMPDIR="$ROOT/.tmp"
mkdir -p "$TMPDIR" "$OUT"; OUT=$(cd "$OUT" && pwd)
rm -rf "$OUT/hil" "$OUT/mods"; mkdir -p "$OUT/hil" "$OUT/mods"
chmod 0777 "$OUT/hil"

go build -buildvcs=false -o "$OUT/a2wpuhil" ./cmd/a2wpuhil || exit 1
P=firmware/wpu-rp2350 R=firmware/wpu-runtime
cc -std=c11 -O2 -I $P/include -I $R/include -o "$OUT/host_cdc_daemon" $P/tests/host_cdc_daemon.c \
    $P/src/{wpu_crc,wpu_ring,wpu_proto,wpu_board_a2pico2,wpu_board_cogs,wpu_board_cogs_open,wpu_usb_cdc}.c \
    $R/src/{wpu_verify,wpu_vm,wpu_rp2350_bridge}.c || exit 1
"$OUT/host_cdc_daemon" emit-modules "$OUT/mods" >/dev/null || exit 1
echo "crc32.wpu: $(sha256sum "$OUT/mods/crc32.wpu" | cut -d' ' -f1) $(stat -c %s "$OUT/mods/crc32.wpu") B"

TWIN_PID="" BR_PID=""
cleanup() {
    docker rm -f "$NAME" >/dev/null 2>&1 || true
    [ -n "$BR_PID" ] && kill -INT "$BR_PID" 2>/dev/null && wait "$BR_PID" 2>/dev/null
    [ -n "$TWIN_PID" ] && kill -INT "$TWIN_PID" 2>/dev/null && wait "$TWIN_PID" 2>/dev/null
    BR_PID="" TWIN_PID=""
    return 0
}
trap cleanup EXIT INT TERM

if [ "$MODE" = mock ]; then
    "$OUT/host_cdc_daemon" pty --seconds 600 >"$OUT/twin.log" 2>&1 &
    TWIN_PID=$!
    for _ in $(seq 50); do grep -q '^READY' "$OUT/twin.log" && break; sleep 0.1; done
    BACKEND=$(awk '/^PTY/{print $2}' "$OUT/twin.log")
    [ -n "$BACKEND" ] || { echo "twin printed no PTY" >&2; exit 1; }
    BRARGS=(-allow-pty)
else
    BACKEND=$DEVICE
    lsusb -d 2e8a: >"$OUT/lsusb-before.txt" 2>&1
    BRARGS=(-lock "$LOCK")
fi
"$OUT/a2wpuhil" -dir "$OUT/hil" -device "$BACKEND" "${BRARGS[@]}" -sock -timeout 1s \
    -trace "$OUT/regtrace.txt" >"$OUT/bridge.log" 2>&1 &
BR_PID=$!
for _ in $(seq 50); do grep -q '^READY' "$OUT/bridge.log" && break; sleep 0.1; done
grep -q '^READY' "$OUT/bridge.log" || { cat "$OUT/bridge.log" >&2; exit 1; }
head -1 "$OUT/bridge.log"

if [ "$PREFLIGHT_ONLY" = 1 ]; then
    timeout 60 python3 scripts/wpuhil-client.py "$OUT/hil/wpuhil.sock" "$OUT/mods" | tee "$OUT/preflight.txt"
    RC=${PIPESTATUS[0]}
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$(dirname "$(dirname "$ROOT")")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "no MAME ROMs" >&2; exit 1; }
    docker rm -f "$NAME" >/dev/null 2>&1 || true
    T0=$(date +%s.%N)
    timeout 300 docker run --rm --name "$NAME" --network none -u "$(id -u):$(id -g)" -e HOME=/tmp \
        -e A2_WPUHIL_DIR=/hil -e A2_WPUHIL_MODS=/mods -e A2_WPUHIL_OUT=/hil/p2-result.txt \
        -v "$ROOT:/work:ro" -v "$OUT/hil:/hil" -v "$OUT/mods:/mods:ro" -v "$ROMSRC:/roms:ro" -w /work \
        apple2-lab:dev mame apple2ee -rompath /roms -sl6 "" -nothrottle -video none -sound none \
        -skip_gameinfo -nomouse -cfg_directory /hil/cfg -nvram_directory /hil/nvram \
        -seconds_to_run 240 -autoboot_script emulator/mame/wpuhil-p2.lua >"$OUT/mame.log" 2>&1
    echo "mame rc=$? wall=$(echo "$(date +%s.%N) - $T0" | bc) s"
    cp "$OUT/hil/p2-result.txt" "$OUT/p2-result.txt" 2>/dev/null
    cat "$OUT/p2-result.txt" 2>/dev/null || tail -20 "$OUT/mame.log"
    grep -qx PASS "$OUT/p2-result.txt" 2>/dev/null; RC=$?
fi
cleanup
tail -1 "$OUT/bridge.log"
LEFT=$(docker ps -a --filter "name=^${NAME}\$" -q | wc -l)
echo "leftover containers: $LEFT" | tee "$OUT/docker-ps-after.txt"
if [ "$MODE" = hil ]; then
    lsusb -d 2e8a: >"$OUT/lsusb-after.txt" 2>&1
    fuser "$DEVICE" >/dev/null 2>&1 && { echo "device still held" >&2; RC=1; } || echo "device released: $DEVICE"
fi
[ "$LEFT" = 0 ] || RC=1
grep -q ' timeouts=0 io=0 rx_underflow=0 tx_overflow=0' "$OUT/bridge.log" || RC=1
echo "test-mame-rp2350-hil ($MODE): $([ "$RC" = 0 ] && echo PASS || echo FAIL)"
exit "$RC"

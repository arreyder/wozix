#!/usr/bin/env bash
# A2-2093: ROCK Bridge Acceptance Test #1 (OWNER.md P1-ROCK-BRIDGE).
#
# One bounded headless -nothrottle MAME boot of full Wozix from the built
# workstation image.  The unmodified /bin/wpuctl, typed at the guest `msh$'
# prompt through emulator/mame/harness.lua, drives slot 6 $C0E0-$C0EF through
# the Lua tap emulator/mame/wpuhil.lua + cmd/a2wpuhil to the mock WPU board
# (firmware/wpu-rp2350/tests/host_cdc_daemon PTY twin):
#
#   wpuctl --slot 6 status                     the mock card answers
#   wpuctl --slot 6 run /root/crc32.wpu ...    loads crc32.wpu on the card,
#                                              executes it on "123456789"
#                                              (0xCBF43926), unloads it
#   wpuctl --slot 6 list                       modules (none): unloaded
#
# The verdict reads /root/at1.log, written by the guest, back off the image
# MAME actually ran on (emu-run.sh copies the staged card to --> run/disk.hdv)
# with cmd/a2minix -- no screen scraping, no device.
#
# usage: scripts/test-a2-2093-rock-bridge-mame.sh [--image PATH] [--out DIR]
#        [--device /dev/ttyACM0]      # HIL-PHYSICAL, only with the
#                                     # [internal-coordination] free
#                                     # and the A2-1912 owner gate open
#
# Default and CI mode is --mock (no device, no flashing, network none).
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 1
IMG="$ROOT/build/disks/maux-direct-workstation.hdv"
OUT="$ROOT/build/a2-2093"
DEVICE=""
while [ $# -gt 0 ]; do
    case "$1" in
    --image) IMG=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --device) DEVICE=$2; shift 2 ;;
    *) echo "usage: $0 [--image PATH] [--out DIR] [--device /dev/ttyACMn]" >&2; exit 2 ;;
    esac
done
MODE=mock; BACKEND=""
if [ -n "$DEVICE" ]; then
    case "$DEVICE" in /dev/ttyACM*) ;; *) echo "refusing device $DEVICE (only /dev/ttyACM*)" >&2; exit 2 ;; esac
    MODE=hil
fi
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a2-2093: --out must be under \$ROOT (MAME mounts \$ROOT at /work)" >&2; exit 2 ;; esac
NAME="${A2_2093_CONTAINER:-a2-2093-at1}"
LOCK="${A2_2093_LOCK:-$(dirname "$ROOT")/[internal-coordination]}"
mkdir -p "$OUT"
rm -rf "$OUT/hil" "$OUT/mods" "$OUT/run"; mkdir -p "$OUT/hil" "$OUT/mods"
chmod 0777 "$OUT/hil"
export GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache"
fail() { echo "test-a2-2093: $*" >&2; exit 1; }

# --- tools -----------------------------------------------------------------
go build -o "$OUT/a2wpuhil" ./cmd/a2wpuhil || fail "a2wpuhil build"
go build -o "$OUT/a2minix" ./cmd/a2minix || fail "a2minix build"
P=firmware/wpu-rp2350 R=firmware/wpu-runtime
cc -std=c11 -O2 -I "$P/include" -I "$R/include" -o "$OUT/host_cdc_daemon" \
    "$P"/tests/host_cdc_daemon.c \
    "$P"/src/{wpu_crc,wpu_ring,wpu_proto,wpu_board_a2pico2,wpu_board_cogs,wpu_board_cogs_open,wpu_usb_cdc}.c \
    "$R"/src/{wpu_verify,wpu_vm,wpu_rp2350_bridge}.c || fail "host_cdc_daemon build"
"$OUT/host_cdc_daemon" emit-modules "$OUT/mods" >/dev/null || fail "emit-modules"
CRC="$OUT/mods/crc32.wpu"
[ -s "$CRC" ] || fail "emit-modules produced no crc32.wpu"
echo "crc32.wpu: $(sha256sum "$CRC" | cut -d' ' -f1) $(stat -c %s "$CRC") B"

# --- ROMs (inside \$ROOT, so MAME sees them under /work) --------------------
if [ -z "${MAME_ROMPATH:-}" ]; then
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || fail "no MAME ROMs (set MAME_ROMPATH)"
    rm -rf "$OUT/roms/mame"; mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    MAME_ROMPATH=$(realpath --relative-to="$ROOT" "$OUT/roms/mame")
    export MAME_ROMPATH
fi

# --- stage a copy of the card: crc32.wpu + the guest script -----------------
[ -f "$IMG" ] || fail "no image $IMG (build with scripts/build-direct-workstation-image.sh)"
echo "image: $(stat -c %s "$IMG") B sha256 $(sha256sum "$IMG" | cut -d' ' -f1)"
CARD="$OUT/card.hdv"
cp "$IMG" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
"$OUT/a2minix" put "$CARD" "$CRC" /root/crc32.wpu >/dev/null || fail "stage crc32.wpu"
"$OUT/a2minix" put "$CARD" scripts/a2-2093-at1.msh /root/at1.msh --mode 0755 >/dev/null || fail "stage at1.msh"
"$OUT/a2minix" cat "$CARD" /root/at1.msh >/dev/null || fail "staged guest script unreadable"
"$OUT/a2minix" ls "$CARD" /bin | tr ' ' '\n' | grep -qx wpuctl || fail "/bin/wpuctl is not on the image"
echo "staged: /root/crc32.wpu + /root/at1.msh on $(basename "$CARD")"

# --- bridge + backend (mock twin by default) --------------------------------
BR_PID="" TWIN_PID=""
cleanup() {
    docker rm -f "$NAME" >/dev/null 2>&1 || true
    [ -n "$BR_PID" ] && kill -INT "$BR_PID" 2>/dev/null && wait "$BR_PID" 2>/dev/null
    [ -n "$TWIN_PID" ] && kill -INT "$TWIN_PID" 2>/dev/null && wait "$TWIN_PID" 2>/dev/null
    BR_PID="" TWIN_PID=""
    return 0
}
trap cleanup EXIT INT TERM
if [ "$MODE" = mock ]; then
    "$OUT/host_cdc_daemon" pty --seconds 1800 >"$OUT/twin.log" 2>&1 &
    TWIN_PID=$!
    for _ in $(seq 100); do grep -q '^READY' "$OUT/twin.log" && break; sleep 0.1; done
    BACKEND=$(awk '/^PTY/{print $2}' "$OUT/twin.log")
    [ -n "$BACKEND" ] || fail "twin printed no PTY"
    BRARGS=(-allow-pty)
else
    BACKEND=$DEVICE
    BRARGS=(-lock "$LOCK")
fi
"$OUT/a2wpuhil" -dir "$OUT/hil" -device "$BACKEND" "${BRARGS[@]}" -sock -timeout 1s \
    -trace "$OUT/regtrace.txt" >"$OUT/bridge.log" 2>&1 &
BR_PID=$!
for _ in $(seq 100); do grep -q '^READY' "$OUT/bridge.log" && break; sleep 0.1; done
grep -q '^READY' "$OUT/bridge.log" || { cat "$OUT/bridge.log" >&2; fail "bridge not ready"; }
echo "bridge ready on $BACKEND ($MODE); tap dir $OUT/hil"

# --- one MAME boot ----------------------------------------------------------
KEYS=$'\r{w:300}\r{w:300}'
KEYS+=$'msh /root/at1.msh\r{w:9000}'
KEYS+=$'sync\r{w:1200}'
HILDIR="/work/$(realpath --relative-to="$ROOT" "$OUT/hil")"
echo "== MAME boot: full Wozix, unmodified /bin/wpuctl -> slot-6 tap -> $MODE board =="
scripts/emu-run.sh -n "$NAME" -i "$CARD" -o "$OUT/run" -p target -d apple2ee \
    -t 600 -f 18000 -k "$KEYS" \
    -e A2_CAPS=off -e A2_KEY_DELAY=4700 -e A2_POST_FRAMES=1800 \
    -e A2_HARNESS_EXTRA=emulator/mame/wpuhil.lua -e "A2_WPUHIL_DIR=$HILDIR" \
    >"$OUT/emu.log" 2>&1
RC=$?
echo "mame rc=$RC"
cleanup

# --- verdict: decode the guest log (msh writes maux text: bit 7 set) --------
# The oracle is the image MAME wrote: emu-run.sh copies the staged card to
# $OUT/run/disk.hdv before the boot.
RUNDISK="$OUT/run/disk.hdv"
[ -f "$RUNDISK" ] || fail "no run image $RUNDISK"
"$OUT/a2minix" cat "$RUNDISK" /root/at1.log >"$OUT/at1.raw" 2>/dev/null
python3 - "$OUT/at1.raw" "$OUT/at1.log" <<'PY'
import sys
raw = open(sys.argv[1], 'rb').read() if len(sys.argv) > 1 else b''
text = bytes(c & 0x7f for c in raw).decode('ascii', 'replace').replace('\r', '\n')
open(sys.argv[2], 'w').write(text)
PY
FAILS=0
check() { if grep -q -- "$1" "$OUT/at1.log"; then echo "  ok   $2"; else echo "  FAIL $2 (missing: $1)"; FAILS=$((FAILS + 1)); fi; }
check 'AT1-BEGIN' 'guest log begins'
# The IDENT banner carries the firmware's identity slot (5, same as the real
# Pico in A2-2020); the bus slot is the tap's 6 ($C0E0-$C0EF), proven by the
# `wpuhil: slot 6 window ...` line checked below and by regtrace.txt.
check 'slot 5 board 0x0001 abi 0x0001 caps 0x0000077f' 'mock card answers status'
check 'AT1-STATUS-RC=0' 'status rc=0'
check '0xcbf43926' 'crc32.wpu result 0xCBF43926'
check 'AT1-RUN-RC=0' 'run (load+exec+unload) rc=0'
check 'modules (none)' 'module table is empty after the unload'
check 'AT1-LIST-RC=0' 'list rc=0'
check 'AT1-END' 'guest log ends'
if grep -qF "wpuhil: slot 6 window \$C0E0-\$C0EF bridged" "$OUT/run/mame.log"; then echo "  ok   MAME tap is the slot-6 \$C0E0-\$C0EF window"; else echo "  FAIL no slot-6 tap line in mame.log"; FAILS=$((FAILS + 1)); fi
if [ -s "$OUT/regtrace.txt" ]; then echo "  ok   tap register trace present: $(wc -l <"$OUT/regtrace.txt") accesses"; else echo "  FAIL slot tap carried no register access"; FAILS=$((FAILS + 1)); fi
# The hard invariants; rx_underflow/malformed are reported as diagnostics
# (wpuctl's init flushes RX 3x and emits one junk sync byte before reset).
if grep -q ' timeouts=0 io=0 rx_underflow=[0-9]* tx_overflow=0' "$OUT/bridge.log" && grep -q ' refused=0' "$OUT/bridge.log"; then
    echo "  ok   bridge counters: $(grep '^STATS' "$OUT/bridge.log" | tail -1)"
else
    echo "  FAIL bridge counters"; FAILS=$((FAILS + 1))
fi
LEFT=$(docker ps -a --filter "name=^${NAME}\$" -q | wc -l)
if [ "$LEFT" = 0 ]; then echo "  ok   0 leftover containers"; else echo "  FAIL $LEFT leftover container(s)"; FAILS=$((FAILS + 1)); fi
if [ "$MODE" = hil ]; then
    if fuser "$DEVICE" >/dev/null 2>&1; then echo "  FAIL device still held"; FAILS=$((FAILS + 1)); else echo "  ok   device released: $DEVICE"; fi
fi
echo "== guest log =="; sed 's/^/  /' "$OUT/at1.log"
[ "$FAILS" = 0 ] && [ "$RC" = 0 ] && { echo "test-a2-2093-rock-bridge-mame ($MODE): PASS"; exit 0; }
echo "test-a2-2093-rock-bridge-mame ($MODE): FAIL ($FAILS checks, mame rc=$RC; see $OUT, $OUT/run/mame.log)"
exit 1

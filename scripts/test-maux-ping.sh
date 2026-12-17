#!/usr/bin/env bash
# M6/A2-531 ping qualification runner. Mirror of scripts/test-maux-logging.sh.
#
#   scripts/test-maux-ping.sh --stage-only
#       HOST-only preflight: run the gcc host test for the pure ping core,
#       build ping.bin, stage it as BIN/PING on a disposable copy of
#       build/disks/maux-unix.po in $ROOT/build/emu/a2-ping.XXXXXX, verify acx
#       export --raw byte-exact + that anc.map has zero net_ping symbols, print
#       the MAME command, exit 0 with 0 MAME invocations.
#
#   scripts/test-maux-ping.sh
#       Full run (needs the MAME reservation + a reachable host).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
PING_BIN="$ROOT/build/bin/maux-llvm/ping.bin"

MAUX_UNIX_DISK=${MAUX_UNIX_DISK:-}
if [[ -z $MAUX_UNIX_DISK ]]; then
    for c in "$ROOT/build/disks/maux-unix.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-unix.po"; do
        [[ -f $c ]] && { MAUX_UNIX_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_UNIX_DISK:-} ]] || { echo "test-maux-ping: no maux-unix.po (set MAUX_UNIX_DISK)" >&2; exit 1; }

STAGE_ONLY=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,16p' "$0"; exit 0 ;;
        *) echo "test-maux-ping: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

echo "== ping host test (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$ROOT/build/ping_host_test" \
    "$ROOT/apps/maux/ping_host_test.c"
"$ROOT/build/ping_host_test" || { echo "test-maux-ping: host test failed" >&2; exit 1; }

echo "== internal/netgw race tests =="
go test -race -count=1 "$ROOT/internal/netgw/..." >/dev/null \
    || { echo "test-maux-ping: netgw race tests failed" >&2; exit 1; }

mkdir -p "$ROOT/build"
make "$PING_BIN" "$A2DISK" >/dev/null
[[ -f $PING_BIN ]] || { echo "test-maux-ping: $PING_BIN missing" >&2; exit 1; }

# 0 B non-caller bloat: anc (which never pings) must link no net_ping/maux_xact.
ancmap="$ROOT/build/bin/maux-llvm/anc.map"
if [[ ! -f $ancmap ]]; then
    make "$ROOT/build/bin/maux-llvm/anc.bin" >/dev/null
fi
n=$(grep -c 'net_ping\|maux_xact\|maux_net_reply' "$ancmap" 2>/dev/null || true)
echo "== anc.map listener/ping symbols: ${n:-0} (want 0) =="
[[ "${n:-0}" == "0" ]] || { echo "test-maux-ping: anc.map links net_ping/maux_xact symbols" >&2; exit 1; }

mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-ping.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/ping.po"
cp "$MAUX_UNIX_DISK" "$DISK"
"$ACX" import -f -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n PING "$PING_BIN" >/dev/null
"$A2DISK" normalize "$DISK"

echo "== staged /BIN entry =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -Eq '^    PING +BIN' || { echo "test-maux-ping: BIN/PING missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'PING'
echo "== byte-exact import/export check =="
"$ACX" export --raw -d "$DISK" -o "$WORK/PING.bin" "BIN/PING"
a=$(sha "$PING_BIN"); b=$(sha "$WORK/PING.bin")
printf '%-11s import=%s export=%s\n' "BIN/PING" "$a" "$b"
[[ "$a" == "$b" ]] || { echo "test-maux-ping: BIN/PING byte mismatch" >&2; exit 1; }

mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p target -f 3600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 \
    -k $'ping -c 2 -p 23 127.0.0.1\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    echo "test-maux-ping: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -q 'PING ' "$WORK/run/screen80.txt" || { echo "test-maux-ping: no PING header" >&2; exit 1; }
echo "test-maux-ping: PASS"

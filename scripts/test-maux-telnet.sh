#!/usr/bin/env bash
# M6/A2-523 telnet qualification runner (apps/maux/telnet.c). Mirror of
# scripts/test-maux-logging.sh.
#
#   scripts/test-maux-telnet.sh --stage-only
#       HOST-only preflight: run the gcc host test for the pure RFC 854 engine,
#       build telnet.bin, stage it as BIN/TELNET on a disposable copy of
#       build/disks/maux-unix.po in $ROOT/build/emu/a2-telnet.XXXXXX, verify
#       acx export --raw byte-exact, print the MAME command, exit 0 with 0 MAME.
#
#   scripts/test-maux-telnet.sh
#       Full run (needs the MAME reservation + a reachable host): boot the
#       staged disk and run `telnet` at a loopback service. A2-1253: the
#       command passes --serial, because 127.0.0.1 is never chip-eligible and
#       the point of this run is the a2netgw serial path. The guarded default
#       (exit 3, nothing on the SSC) is covered HOST-only by
#       scripts/check-net-raw.py.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# Worktree checkouts sit under a parent with a stray hg dir; keep make's Go
# tools (a2disk) building.
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
TEL_BIN="$ROOT/build/bin/maux-llvm/telnet.bin"

MAUX_UNIX_DISK=${MAUX_UNIX_DISK:-}
if [[ -z $MAUX_UNIX_DISK ]]; then
    for c in "$ROOT/build/disks/maux-unix.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-unix.po"; do
        [[ -f $c ]] && { MAUX_UNIX_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_UNIX_DISK:-} ]] || { echo "test-maux-telnet: no maux-unix.po (set MAUX_UNIX_DISK)" >&2; exit 1; }

STAGE_ONLY=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,17p' "$0"; exit 0 ;;
        *) echo "test-maux-telnet: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

echo "== telnet host test (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$ROOT/build/telnet_host_test" \
    "$ROOT/apps/maux/telnet_host_test.c"
"$ROOT/build/telnet_host_test" || { echo "test-maux-telnet: host test failed" >&2; exit 1; }

mkdir -p "$ROOT/build"
make "$TEL_BIN" "$A2DISK" >/dev/null
[[ -f $TEL_BIN ]] || { echo "test-maux-telnet: $TEL_BIN missing" >&2; exit 1; }

mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-telnet.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/telnet.po"
cp "$MAUX_UNIX_DISK" "$DISK"
"$ACX" import -f -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n TELNET "$TEL_BIN" >/dev/null
"$A2DISK" normalize "$DISK"

echo "== staged /BIN entry =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -Eq '^    TELNET +BIN' || { echo "test-maux-telnet: BIN/TELNET missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'TELNET'
echo "== byte-exact import/export check =="
"$ACX" export --raw -d "$DISK" -o "$WORK/TELNET.bin" "BIN/TELNET"
a=$(sha "$TEL_BIN"); b=$(sha "$WORK/TELNET.bin")
printf '%-11s import=%s export=%s\n' "BIN/TELNET" "$a" "$b"
[[ "$a" == "$b" ]] || { echo "test-maux-telnet: BIN/TELNET byte mismatch" >&2; exit 1; }

mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p target -f 3600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 \
    -k $'telnet --serial 127.0.0.1 23\r\x1dq\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    echo "test-maux-telnet: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -q 'Escape character' "$WORK/run/screen80.txt" || { echo "test-maux-telnet: no banner" >&2; exit 1; }
echo "test-maux-telnet: PASS"

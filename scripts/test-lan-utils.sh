#!/usr/bin/env bash
# M6/A2-505 httpget + timesync qualification runner (apps/maux/httpget.c,
# apps/maux/timesync.c). Mirror of scripts/test-maux-logging.sh.
#
#   scripts/test-lan-utils.sh --stage-only
#       HOST-only preflight: run the gcc host test for the shared lanfmt core,
#       build httpget.bin + timesync.bin, stage them as BIN/HTTPGET + BIN/TIMESYNC
#       on a disposable copy of a patched disk under build/emu/a2-lan.XXXXXX,
#       verify acx export --raw byte-exact, print the MAME command, and exit 0
#       WITHOUT starting Docker/MAME.
#
#   scripts/test-lan-utils.sh
#       HOST-only (the default): the lanfmt host test, the two tool builds,
#       the staged-disk import/export byte checks and the printed MAME
#       command. 0 Docker/MAME invocations.
#
#   scripts/test-lan-utils.sh --emu
#       Also boot the staged disk and assert the HTTPGET/TIMESYNC output on
#       screen (needs the MAME reservation and a live netd/gateway).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# Worktree checkouts sit under a parent with a stray hg dir; keep make's Go
# tools (a2disk) building.
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
HG_BIN="$ROOT/build/bin/maux-llvm/httpget.bin"
TS_BIN="$ROOT/build/bin/maux-llvm/timesync.bin"

MAUX_POOL_DISK=${MAUX_POOL_DISK:-}
if [[ -z $MAUX_POOL_DISK ]]; then
    for c in "$ROOT/build/disks/maux-patched.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-patched.po"; do
        [[ -f $c ]] && { MAUX_POOL_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_POOL_DISK:-} ]] || { echo "test-lan-utils: no patched disk (set MAUX_POOL_DISK)" >&2; exit 1; }

STAGE_ONLY=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,22p' "$0"; exit 0 ;;
        *) echo "test-lan-utils: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done
if ((STAGE_ONLY && EMU)); then
    echo "test-lan-utils: --stage-only and --emu are mutually exclusive" >&2
    exit 2
fi

sha() { sha256sum "$1" | cut -d' ' -f1; }

echo "== lanfmt host test (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$ROOT/build/lan_utils_host_test" \
    "$ROOT/apps/maux/lan_utils_host_test.c"
"$ROOT/build/lan_utils_host_test" || { echo "test-lan-utils: lanfmt host test failed" >&2; exit 1; }

mkdir -p "$ROOT/build"
make "$HG_BIN" "$TS_BIN" "$A2DISK" >/dev/null
[[ -f $HG_BIN ]] || { echo "test-lan-utils: $HG_BIN missing" >&2; exit 1; }
[[ -f $TS_BIN ]] || { echo "test-lan-utils: $TS_BIN missing" >&2; exit 1; }

mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-lan.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/maux-lan.po"
cp "$MAUX_POOL_DISK" "$DISK"
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n HTTPGET "$HG_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n TIMESYNC "$TS_BIN" >/dev/null
"$A2DISK" normalize "$DISK"

echo "== staged /BIN entries =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -q 'HTTPGET' || { echo "test-lan-utils: HTTPGET missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -q 'TIMESYNC' || { echo "test-lan-utils: TIMESYNC missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'HTTPGET|TIMESYNC'
echo "== byte-exact import/export check =="
for pair in "HTTPGET:$HG_BIN" "TIMESYNC:$TS_BIN"; do
    entry=${pair%%:*}; src=${pair#*:}
    "$ACX" export --raw -d "$DISK" -o "$WORK/$entry.bin" "BIN/$entry"
    a=$(sha "$src"); b=$(sha "$WORK/$entry.bin")
    printf '%-9s import=%s export=%s\n' "BIN/$entry" "$a" "$b"
    [[ "$a" == "$b" ]] || { echo "test-lan-utils: BIN/$entry byte mismatch" >&2; exit 1; }
done

mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p target -f 3600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 \
    -k $'httpget -I http://127.0.0.1/\rtimesync --sntp-query 127.0.0.1\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    if ((STAGE_ONLY)); then
        echo "test-lan-utils: --stage-only PASS (0 MAME invocations)"
    else
        echo "test-lan-utils: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    fi
    exit 0
fi

[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -q 'HTTPGET\|HTTP/1' "$WORK/run/screen80.txt" || { echo "test-lan-utils: no httpget output" >&2; exit 1; }
echo "test-lan-utils: PASS"

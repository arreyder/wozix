#!/usr/bin/env bash
# M6/A2-527 inetd + telnetd qualification runner. Mirror of
# scripts/test-maux-logging.sh.
#
#   scripts/test-maux-inetd.sh --stage-only
#       HOST-only preflight: run the gcc host test for the pure telnetd IAC
#       filter, build inetd.bin, stage it as BIN/INETD plus ETC/INETD.CONF on a
#       disposable copy of build/disks/maux-unix.po in
#       $ROOT/build/emu/a2-inetd.XXXXXX, verify acx export --raw byte-exact,
#       print the MAME command, exit 0 with 0 MAME invocations.
#
#   scripts/test-maux-inetd.sh
#       Full run (needs the MAME reservation): boot the staged disk, run
#       `inetd -1`, and connect from the host.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# Worktree checkouts sit under a parent with a stray hg dir; keep make's Go
# tools (a2disk) building.
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
INETD_BIN="$ROOT/build/bin/maux-llvm/inetd.bin"
CONF="$ROOT/etc/inetd.conf"

MAUX_UNIX_DISK=${MAUX_UNIX_DISK:-}
if [[ -z $MAUX_UNIX_DISK ]]; then
    for c in "$ROOT/build/disks/maux-unix.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-unix.po"; do
        [[ -f $c ]] && { MAUX_UNIX_DISK=$c; break; }
    done
fi
STAGE_ONLY=0
HOST_ONLY=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --host-only) HOST_ONLY=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "test-maux-inetd: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

echo "== telnetd host test (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$ROOT/build/telnetd_host_test" \
    "$ROOT/apps/maux/telnetd_host_test.c"
"$ROOT/build/telnetd_host_test" || { echo "test-maux-inetd: host test failed" >&2; exit 1; }

echo "== inetd_conf parser host test (A2-3525 port overflow) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/inetd_conf_host_test" \
    "$ROOT/apps/maux/inetd_conf_host_test.c"
"$ROOT/build/inetd_conf_host_test" \
    || { echo "test-maux-inetd: inetd_conf host test failed" >&2; exit 1; }

echo "== inetd_capacity admission host test (A2-3525 reserves) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/inetd_capacity_host_test" \
    "$ROOT/apps/maux/inetd_capacity_host_test.c"
"$ROOT/build/inetd_capacity_host_test" \
    || { echo "test-maux-inetd: inetd_capacity host test failed" >&2; exit 1; }

echo "== internal/netgw race tests =="
GOFLAGS="${GOFLAGS}" go test -race -count=1 "$ROOT/internal/netgw/..." >/dev/null \
    || { echo "test-maux-inetd: netgw race tests failed" >&2; exit 1; }

# --host-only (A2-3529): the pr-qualify host-fast path has no staged
# maux-unix.po; run the disk-free host checks above and defer the
# staging half to --full (trunk-ci builds the card first).
if [[ $HOST_ONLY -eq 1 ]]; then
    echo "test-maux-inetd: HOST-only PASS (0 MAME invocations; staging deferred to --full)"
    exit 0
fi
[[ -f ${MAUX_UNIX_DISK:-} ]] || { echo "test-maux-inetd: no maux-unix.po (set MAUX_UNIX_DISK)" >&2; exit 1; }

mkdir -p "$ROOT/build"
make "$INETD_BIN" "$A2DISK" >/dev/null
[[ -f $INETD_BIN ]] || { echo "test-maux-inetd: $INETD_BIN missing" >&2; exit 1; }
[[ -f $CONF ]] || { echo "test-maux-inetd: $CONF missing" >&2; exit 1; }

mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-inetd.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/inetd.po"
cp "$MAUX_UNIX_DISK" "$DISK"
"$ACX" mkdir -d "$DISK" ETC >/dev/null 2>&1 || true
"$ACX" import -f -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n INETD "$INETD_BIN" >/dev/null
"$ACX" import -f -d "$DISK" --raw -t TXT --dir=ETC -n INETD.CONF "$CONF" >/dev/null
"$A2DISK" normalize "$DISK"

echo "== staged files =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -Eq '^    INETD +BIN' || { echo "test-maux-inetd: BIN/INETD missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -Eq '^    INETD.CONF +TXT' || { echo "test-maux-inetd: ETC/INETD.CONF missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'INETD'
echo "== byte-exact import/export check =="
for pair in "BIN/INETD:$INETD_BIN" "ETC/INETD.CONF:$CONF"; do
    path=${pair%%:*}; src=${pair#*:}
    out=$(printf '%s' "$path" | tr '/' '_')
    "$ACX" export --raw -d "$DISK" -o "$WORK/$out" "$path"
    a=$(sha "$src"); b=$(sha "$WORK/$out")
    printf '%-15s import=%s export=%s\n' "$path" "$a" "$b"
    [[ "$a" == "$b" ]] || { echo "test-maux-inetd: $path byte mismatch" >&2; exit 1; }
done

mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p target -f 3600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 \
    -k $'inetd -1\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    echo "test-maux-inetd: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -q 'inetd:' "$WORK/run/screen80.txt" || { echo "test-maux-inetd: no inetd banner" >&2; exit 1; }
echo "test-maux-inetd: PASS"

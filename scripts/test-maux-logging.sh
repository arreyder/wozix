#!/usr/bin/env bash
# N10/A2-502 logger + dmesg qualification runner (apps/maux/logger.c,
# apps/maux/dmesg.c). Mirror of scripts/test-viaprobe.sh.
#
#   scripts/test-maux-logging.sh --stage-only
#       HOST-only preflight: run the gcc host test for the shared logfmt core,
#       build logger.bin + dmesg.bin, stage them as BIN/LOGGER + BIN/DMESG on a
#       disposable copy of a patched disk under build/emu/a2-log.XXXXXX, verify
#       acx export --raw byte-exact, print the MAME command, and exit 0 WITHOUT
#       starting Docker/MAME.
#
#   scripts/test-maux-logging.sh
#       Full run (needs the MAME reservation): boot the staged disk and assert
#       the LOGGER/DMESG output on screen.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# Worktree checkouts sit under a parent with a stray hg dir, so Go's VCS
# auto-detection fails; keep `make` (a2disk/a2screen) building.
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
LOG_BIN="$ROOT/build/bin/maux-llvm/logger.bin"
DMESG_BIN="$ROOT/build/bin/maux-llvm/dmesg.bin"

MAUX_POOL_DISK=${MAUX_POOL_DISK:-}
if [[ -z $MAUX_POOL_DISK ]]; then
    for c in "$ROOT/build/disks/maux-patched.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-patched.po"; do
        [[ -f $c ]] && { MAUX_POOL_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_POOL_DISK:-} ]] || { echo "test-maux-logging: no patched disk (set MAUX_POOL_DISK)" >&2; exit 1; }

STAGE_ONLY=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,18p' "$0"; exit 0 ;;
        *) echo "test-maux-logging: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

# Host unit test for the shared logfmt core (gcc, no MAME).  A2-1818: the
# RFC 3164 host field (hn_read_path/lf_set_host, apple2e fallback) is part of
# this test, so run it plain and under ASan/UBSan.
echo "== logfmt host test (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$ROOT/build/logger_host_test" \
    "$ROOT/apps/maux/logger_host_test.c"
"$ROOT/build/logger_host_test" || { echo "test-maux-logging: logfmt host test failed" >&2; exit 1; }
echo "== logfmt host test (ASan/UBSan) =="
gcc -std=c99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -fno-sanitize-recover=all -o "$ROOT/build/logger_host_test.asan" \
    "$ROOT/apps/maux/logger_host_test.c"
"$ROOT/build/logger_host_test.asan" || { echo "test-maux-logging: logfmt ASan/UBSan host test failed" >&2; exit 1; }

mkdir -p "$ROOT/build"
make "$LOG_BIN" "$DMESG_BIN" "$A2DISK" >/dev/null
[[ -f $LOG_BIN ]] || { echo "test-maux-logging: $LOG_BIN missing" >&2; exit 1; }
[[ -f $DMESG_BIN ]] || { echo "test-maux-logging: $DMESG_BIN missing" >&2; exit 1; }

mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-log.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/maux-log.po"
cp "$MAUX_POOL_DISK" "$DISK"
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n LOGGER "$LOG_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n DMESG "$DMESG_BIN" >/dev/null
"$A2DISK" normalize "$DISK"

echo "== staged /BIN entries =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -q 'LOGGER' || { echo "test-maux-logging: LOGGER missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -q 'DMESG' || { echo "test-maux-logging: DMESG missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'LOGGER|DMESG'
echo "== byte-exact import/export check =="
for pair in "LOGGER:$LOG_BIN" "DMESG:$DMESG_BIN"; do
    entry=${pair%%:*}; src=${pair#*:}
    "$ACX" export --raw -d "$DISK" -o "$WORK/$entry.bin" "BIN/$entry"
    a=$(sha "$src"); b=$(sha "$WORK/$entry.bin")
    printf '%-8s import=%s export=%s\n' "BIN/$entry" "$a" "$b"
    [[ "$a" == "$b" ]] || { echo "test-maux-logging: BIN/$entry byte mismatch" >&2; exit 1; }
done

mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p target -f 3600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 \
    -k $'logger -s -t boot hello\rlogger -t boot -f /usr/log/dmesg via-boot\rdmesg -n 1\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    echo "test-maux-logging: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -q 'apple2e boot: hello' "$WORK/run/screen80.txt" || { echo "test-maux-logging: no logger echo" >&2; exit 1; }
# dmesg -n 1 must print the line logger wrote to /usr/log/dmesg (A2-517:
# the old -k ran `logger -f /usr/log/dmesg -n 1`, which never ran dmesg).
grep -q 'via-boot' "$WORK/run/screen80.txt" || { echo "test-maux-logging: dmesg did not print the boot line" >&2; exit 1; }
echo "test-maux-logging: PASS"

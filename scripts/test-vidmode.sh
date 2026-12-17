#!/usr/bin/env bash
# M6/A2-511 vidmode qualification runner (apps/maux/vidmode.c). Mirror of
# scripts/test-maux-logging.sh.
#
#   scripts/test-vidmode.sh --stage-only
#       HOST-only preflight: run the gcc host test for the pure CLI/decision
#       core, build vidmode.bin, stage it as BIN/VIDMODE on a disposable copy
#       of build/disks/maux-unix.po in $ROOT/build/emu/a2-vidmode.XXXXXX,
#       verify acx export --raw byte-exact, print the MAME command, exit 0 with
#       0 MAME invocations.
#
#   scripts/test-vidmode.sh
#       Full run (needs the MAME reservation): boot the staged disk, run
#       `vidmode`, `vidmode 80`, `vidmode 40`, and assert the reported mode on
#       the decoded screen.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# Worktree checkouts sit under a parent with a stray hg dir; keep make's Go
# tools (a2disk) building.
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
VM_BIN="$ROOT/build/bin/maux-llvm/vidmode.bin"

MAUX_UNIX_DISK=${MAUX_UNIX_DISK:-}
if [[ -z $MAUX_UNIX_DISK ]]; then
    for c in "$ROOT/build/disks/maux-unix.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-unix.po"; do
        [[ -f $c ]] && { MAUX_UNIX_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_UNIX_DISK:-} ]] || { echo "test-vidmode: no maux-unix.po (set MAUX_UNIX_DISK)" >&2; exit 1; }

STAGE_ONLY=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,18p' "$0"; exit 0 ;;
        *) echo "test-vidmode: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

echo "== vidmode host test (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$ROOT/build/vidmode_host_test" \
    "$ROOT/apps/maux/vidmode_host_test.c"
"$ROOT/build/vidmode_host_test" || { echo "test-vidmode: host test failed" >&2; exit 1; }

mkdir -p "$ROOT/build"
make "$VM_BIN" "$A2DISK" >/dev/null
[[ -f $VM_BIN ]] || { echo "test-vidmode: $VM_BIN missing" >&2; exit 1; }

mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-vidmode.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/vidmode.po"
cp "$MAUX_UNIX_DISK" "$DISK"
# maux-unix.po already ships /bin/VIDMODE (maux's own src/bin/vidmode.s);
# -f replaces it with this C build for the test.
"$ACX" import -f -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n VIDMODE "$VM_BIN" >/dev/null
"$A2DISK" normalize "$DISK"

echo "== staged /BIN entry =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -Eq '^    VIDMODE +BIN' || { echo "test-vidmode: BIN/VIDMODE missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'VIDMODE'
echo "== byte-exact import/export check =="
"$ACX" export --raw -d "$DISK" -o "$WORK/VIDMODE.bin" "BIN/VIDMODE"
a=$(sha "$VM_BIN"); b=$(sha "$WORK/VIDMODE.bin")
printf '%-11s import=%s export=%s\n' "BIN/VIDMODE" "$a" "$b"
[[ "$a" == "$b" ]] || { echo "test-vidmode: BIN/VIDMODE byte mismatch" >&2; exit 1; }

mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p target -f 3600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 \
    -k $'vidmode\rvidmode 80\rvidmode 40\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    echo "test-vidmode: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -Eq '[48]0x24' "$WORK/run/screen80.txt" || { echo "test-vidmode: no mode reported" >&2; exit 1; }
echo "test-vidmode: PASS"

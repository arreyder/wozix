#!/usr/bin/env bash
# N11 bankbench qualification runner (apps/maux/bankbench.c, SYS_POOL).
# Mirror of scripts/test-native-pkg.sh.
#
#   scripts/test-bankbench.sh --stage-only
#       HOST-only preflight: build bankbench.bin, stage it as BIN/BANKBENCH on a
#       disposable copy of a pool-patched disk under build/emu/a2-bankbench.XXXXXX,
#       verify acx export --raw byte-exact, print the MAME command, and exit 0
#       WITHOUT starting Docker/MAME.
#
#   scripts/test-bankbench.sh
#       Full run (needs the MAME reservation): boot the staged disk and run
#       /bin/bankbench, checking the BANKBENCH ... status=OK table + DONE.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
BB_BIN="$ROOT/build/bin/maux-llvm/bankbench.bin"

# Disposable pool-patched source disk: env override, else the worktree, else the
# sibling integ checkout.
MAUX_POOL_DISK=${MAUX_POOL_DISK:-}
if [[ -z $MAUX_POOL_DISK ]]; then
    for c in "$ROOT/build/disks/maux-patched.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-patched.po"; do
        [[ -f $c ]] && { MAUX_POOL_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_POOL_DISK:-} ]] || { echo "test-bankbench: no pool-patched disk (set MAUX_POOL_DISK)" >&2; exit 1; }

STAGE_ONLY=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        -h|--help) sed -n '2,18p' "$0"; exit 0 ;;
        *) echo "test-bankbench: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

# 1. Build the microbenchmark (+ SDK deps) and the disk tool.
mkdir -p "$ROOT/build"
make "$BB_BIN" "$A2DISK" >/dev/null
[[ -f $BB_BIN ]] || { echo "test-bankbench: $BB_BIN missing" >&2; exit 1; }

# 2. Stage a disposable disk under build/emu (emu-run.sh passes $ROOT-relative
#    paths into Docker's -v "$ROOT:/work").
mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-bankbench.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/bankbench.po"
cp "$MAUX_POOL_DISK" "$DISK"
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n BANKBENCH "$BB_BIN" >/dev/null
"$A2DISK" normalize "$DISK"

# 3. Directory listing + byte-exact export.
echo "== staged /BIN entry =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -q 'BANKBENCH' || { echo "test-bankbench: BANKBENCH missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'BANKBENCH'
echo "== byte-exact import/export check =="
"$ACX" export --raw -d "$DISK" -o "$WORK/BANKBENCH.bin" "BIN/BANKBENCH"
a=$(sha "$BB_BIN")
b=$(sha "$WORK/BANKBENCH.bin")
printf '%-10s import=%s export=%s\n' "BIN/BANKBENCH" "$a" "$b"
[[ "$a" == "$b" ]] || { echo "test-bankbench: BIN/BANKBENCH byte mismatch" >&2; exit 1; }

# 4. The MAME command Agent 2 would run (printed always; executed only in full mode).
mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -f 3600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 -k $'bankbench\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY)); then
    echo "test-bankbench: --stage-only PASS (0 MAME invocations)"
    exit 0
fi

# 5. Full run (MAME reservation).
[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -q 'BANKBENCH DONE' "$WORK/run/screen80.txt"
! grep -q 'status=FAIL' "$WORK/run/screen80.txt"
echo "test-bankbench: PASS (bankbench SYS_POOL table)"

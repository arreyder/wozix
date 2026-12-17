#!/usr/bin/env bash
# N10 viaprobe qualification runner (apps/maux/viaprobe.c). Mirror of
# scripts/test-bankbench.sh.
#
#   scripts/test-viaprobe.sh --stage-only
#       HOST-only preflight: build viaprobe.bin, stage it as BIN/VIAPROBE on a
#       disposable copy of a patched disk under build/emu/a2-viaprobe.XXXXXX,
#       verify acx export --raw byte-exact, print the MAME command, and exit 0
#       WITHOUT starting Docker/MAME.
#
#   scripts/test-viaprobe.sh [--no-card]
#       Full run (needs the MAME reservation): boot the staged disk with the
#       `target` profile (-sl4 mockingboard) and assert the VIAPROBE status=OK
#       table; --no-card uses the `target-nomb` profile (-sl4 cleared, still
#       -aux rw3/-sl7 a2sd so emu-run.sh -hard works) and asserts status=NONE.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
VP_BIN="$ROOT/build/bin/maux-llvm/viaprobe.bin"

MAUX_POOL_DISK=${MAUX_POOL_DISK:-}
if [[ -z $MAUX_POOL_DISK ]]; then
    for c in "$ROOT/build/disks/maux-patched.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-patched.po"; do
        [[ -f $c ]] && { MAUX_POOL_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_POOL_DISK:-} ]] || { echo "test-viaprobe: no patched disk (set MAUX_POOL_DISK)" >&2; exit 1; }

STAGE_ONLY=0
EMU=0
NOCARD=0
PROFILE=${MAME_PROFILE:-target}
a_expect='status=OK'
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        --no-card) PROFILE=target-nomb; a_expect='status=NONE'; NOCARD=1 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "test-viaprobe: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

# Host unit test for the read-only slot-signature classifier (gcc, no MAME).
echo "== viaprobe signature classifier (gcc host test) =="
if gcc -O0 -w -o "$ROOT/build/viaprobe_sig_test" "$ROOT/tests/test_viaprobe_sig.c" 2>/dev/null; then
    "$ROOT/build/viaprobe_sig_test" || { echo "test-viaprobe: signature classifier test failed" >&2; exit 1; }
else
    echo "test-viaprobe: signature classifier test build failed" >&2; exit 1
fi

mkdir -p "$ROOT/build"
make "$VP_BIN" "$A2DISK" >/dev/null
[[ -f $VP_BIN ]] || { echo "test-viaprobe: $VP_BIN missing" >&2; exit 1; }

mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-viaprobe.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/viaprobe.po"
cp "$MAUX_POOL_DISK" "$DISK"
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n VIAPROBE "$VP_BIN" >/dev/null
# --no-card boots tickless (TIMER_MD_COOP), where -k keystrokes never wake
# TTY_READ: boot-trigger via /etc/rc instead (maux pid 1 runs ETC/RC before
# the interactive shell; \r terminates the ProDOS TXT line).
if ((NOCARD)); then
    printf '/bin/viaprobe\r' >"$WORK/rc.txt"
    "$ACX" delete -d "$DISK" ETC/RC 2>/dev/null || true
    "$ACX" import -d "$DISK" --raw -t TXT -a 0x0000 --dir=ETC -n RC "$WORK/rc.txt" >/dev/null
fi
"$A2DISK" normalize "$DISK"

echo "== staged /BIN entry =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -q 'VIAPROBE' || { echo "test-viaprobe: VIAPROBE missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'VIAPROBE'
echo "== byte-exact import/export check =="
"$ACX" export --raw -d "$DISK" -o "$WORK/VIAPROBE.bin" "BIN/VIAPROBE"
a=$(sha "$VP_BIN")
b=$(sha "$WORK/VIAPROBE.bin")
printf '%-10s import=%s export=%s\n' "BIN/VIAPROBE" "$a" "$b"
[[ "$a" == "$b" ]] || { echo "test-viaprobe: BIN/VIAPROBE byte mismatch" >&2; exit 1; }

# The `target` profile supplies the Mockingboard slot: `-sl4 mockingboard`
# (emulator/mame/profiles/target); emu-run.sh has no per-run slot flag.
# --no-card runs shorter with no -k (the ETC/RC trigger replaces keystrokes).
if ((NOCARD)); then
    mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p "$PROFILE" -f 1800 \
        -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 )
else
    mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p "$PROFILE" -f 3600 \
        -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 -k $'viaprobe\r' )
fi
echo "== MAME 0.285 command (profile $PROFILE, staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    if ((NOCARD)); then
        printf '%s\n' "$listing" | grep -Eq '^    RC +TXT' \
            || { echo "test-viaprobe: ETC/RC trigger missing" >&2; exit 1; }
    fi
    echo "test-viaprobe: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -q 'VIAPROBE' "$WORK/run/screen80.txt"
grep -q "$a_expect" "$WORK/run/screen80.txt" || { echo "test-viaprobe: expected $a_expect" >&2; exit 1; }
echo "test-viaprobe: PASS (VIAPROBE $a_expect)"

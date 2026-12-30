#!/usr/bin/env bash
# N19 concurrent-writer pipe atomicity qualification runner (kernel patch 0015,
# PIPE_BUF=128). Mirror of scripts/test-pipe-leak.sh.
#
#   scripts/test-pipe-atomicity.sh --stage-only
#       HOST-only preflight: build the patched (0015) kernel + both cpipeatom
#       binaries, import them onto a disposable copy of build/disks/maux-patched.po
#       in /tmp as BIN/CPIPEATOM (cc65) and BIN/LCPIPEATOM (LLVM-MOS), verify both
#       entries byte-exactly via acx, print the MAME command it would run, and
#       exit 0 WITHOUT starting Docker/MAME.
#
#   scripts/test-pipe-atomicity.sh
#       Full run (needs the MAME reservation): boot maux-patched.po in MAME 0.285
#       and run /bin/cpipeatom and /bin/lcpipeatom, checking CPIPEATOM OK with no
#       FAIL on the decoded 80-column screen.
#
#   scripts/test-pipe-atomicity.sh --repro-stock
#       Full run plus the pre-0015 stock maux-1.0.po sidecar (expects interleaving;
#       this is informational and does not fail the run).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
PATCHED="$ROOT/build/disks/maux-patched.po"
CC65_BIN="$ROOT/build/bin/maux/cpipeatom.bin"
LLVM_BIN="$ROOT/build/bin/maux-llvm/cpipeatom.bin"

STAGE_ONLY=0
EMU=0
REPRO_STOCK=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        --repro-stock) REPRO_STOCK=1 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "test-pipe-atomicity: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

# 1. Kernel + both guest binaries must be buildable from this tree.
if [[ ! -f $PATCHED ]]; then
    echo "test-pipe-atomicity: $PATCHED missing (run os/maux/build.sh patched with 0015)" >&2
    exit 1
fi
make cpipeatom >/dev/null
for f in "$CC65_BIN" "$LLVM_BIN"; do
    [[ -f $f ]] || { echo "test-pipe-atomicity: missing $f" >&2; exit 1; }
done

# 2. Stage a disposable disk under build/emu: scripts/emu-run.sh passes
#    $ROOT-relative paths into Docker's `-v "$ROOT:/work"` mount, so a /tmp
#    path would be invalid inside the container.
mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-n19.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/n19.po"
cp "$PATCHED" "$DISK"
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n CPIPEATOM "$CC65_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n LCPIPEATOM "$LLVM_BIN" >/dev/null
"$A2DISK" normalize "$DISK"

# 3. Directory listing + byte-exact export of both entries.
echo "== staged /BIN entries =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -q 'CPIPEATOM' || { echo "test-pipe-atomicity: CPIPEATOM missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -q 'LCPIPEATOM' || { echo "test-pipe-atomicity: LCPIPEATOM missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'CPIPEATOM|LCPIPEATOM'
echo "== byte-exact import/export check =="
for pair in "CPIPEATOM:$CC65_BIN" "LCPIPEATOM:$LLVM_BIN"; do
    name=${pair%%:*}
    src=${pair#*:}
    "$ACX" export --raw -d "$DISK" -o "$WORK/$name.bin" "BIN/$name"
    a=$(sha "$src")
    b=$(sha "$WORK/$name.bin")
    printf '%-11s import=%s export=%s\n' "$name" "$a" "$b"
    [[ "$a" == "$b" ]] || { echo "test-pipe-atomicity: $name byte mismatch" >&2; exit 1; }
done

# 4. The MAME command Agent 2 would run (printed always; executed only in full mode).
mame_cc65=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run-cc65" -f 4500 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=3200 -k $'cpipeatom\r' )
mame_llvm=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run-llvm" -f 4500 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=3200 -k $'lcpipeatom\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cc65[*]}"
printf '  %s\n' "${mame_llvm[*]}"

if ((STAGE_ONLY || !EMU)); then
    echo "test-pipe-atomicity: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

# 5. Full run: boot MAME on the disposable disk, both toolchains.
[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
run_one() { # tag emu-run-args...
    local tag=$1
    shift
    "$@" >/dev/null
    "$A2SCREEN" "$tag/snap.png" | tee "$tag/screen80.txt"
    ! grep -q 'FAIL' "$tag/screen80.txt"
    grep -q 'CPIPEATOM OK' "$tag/screen80.txt"
}
run_one "$WORK/run-cc65" "${mame_cc65[@]}"
echo "test-pipe-atomicity: cc65 cpipeatom OK"
run_one "$WORK/run-llvm" "${mame_llvm[@]}"
echo "test-pipe-atomicity: llvm-mos lcpipeatom OK"

if ((REPRO_STOCK)); then
    echo "== pre-0015 stock maux-1.0.po (informational: interleaving expected) =="
    STOCK="$WORK/stock.po"
    cp "$ROOT/third_party/cache/maux-1.0.po" "$STOCK"
    "$ACX" import -d "$STOCK" --raw -t BIN -a 0x0800 --dir=BIN -n CPIPEATOM "$CC65_BIN" >/dev/null
    "$A2DISK" normalize "$STOCK"
    scripts/emu-run.sh -i "$STOCK" -o "$WORK/run-stock" -f 4500 \
        -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=3200 -k $'cpipeatom\r' >/dev/null || true
    "$A2SCREEN" "$WORK/run-stock/snap.png" | tee "$WORK/run-stock/screen80.txt" || true
    echo "(stock run informational; not a pass/fail gate)"
fi

echo "test-pipe-atomicity: PASS (cc65 + llvm-mos, PIPE_BUF=128)"

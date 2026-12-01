#!/usr/bin/env bash
# Run the standalone compiler matrix. With --mame, also run the disk probes.
set -euo pipefail
cd "$(dirname "$0")/../../.."
usage() {
    echo "usage: $0 [--mame [0001-0007.po 0001-0008.po]]" >&2
    exit 2
}
if (( $# )); then
    [[ $1 == --mame ]] || usage
    shift
    (( $# == 0 || $# == 2 )) || usage
    mame=1
else
    mame=0
fi

mkdir -p build/reports
out=$(mktemp -d build/reports/mos-cmpzero.XXXXXX)
echo "$out"
src=tests/compiler/mos-cmpzero
llvm=${LLVM_MOS:-toolchains/.install/llvm-mos/bin}
cc=toolchains/.install/cc65/bin
acx=toolchains/.install/bin/acx
export GOCACHE="${GOCACHE:-$PWD/build/cache/go}"
exec 3>"$out/commands.log"
BASH_XTRACEFD=3
set -x
{
    "$llvm/mos-sim-clang" --version
    "$cc/cl65" --version
    "$cc/sim65" --version
    git rev-parse HEAD
} >"$out/versions.txt" 2>&1

sim_mos() {
    local label=$1 check=$2
    shift 2
    "$llvm/mos-sim-clang" -mcpu=mos65c02 -DSIMULATED "$@" \
        "$check" "$src/driver.c" "$src/seed.s" -o "$out/$label.sim"
    timeout 15 "$llvm/mos-sim" --cmos "$out/$label.sim" >"$out/$label.bin"
}

for opt in 0 1 2 3 s z; do
    "$llvm/mos-sim-clang" -mcpu=mos65c02 -fno-lto "-O$opt" -S \
        "$src/check.c" -o "$out/mos-O$opt.s"
    sim_mos "mos-O$opt" "$src/check.c" -fno-lto "-O$opt"
done
sim_mos mos-Os-lto "$src/check.c" -Os -flto
sim_mos mos-Oz-lto "$src/check.c" -Oz -flto
"$llvm/mos-sim-clang" -mcpu=mos65c02 -Os -fno-lto -S -emit-llvm \
    "$src/check.c" -o "$out/mos-Os.ll"
"$llvm/mos-sim-clang" -mcpu=mos65c02 -Os -fno-lto -S \
    -mllvm -print-before=mos-late-opt -mllvm -print-after=mos-late-opt \
    "$src/check.c" -o "$out/mos-Os.s" 2>"$out/mos-late-opt.mir"

sed 's/if (!ok)/if (ok)/' "$src/check.c" >"$out/positive.c"
sed '/observe();/d' "$src/check.c" >"$out/no-call.c"
sim_mos mos-Os-positive "$out/positive.c" -fno-lto -Os
sim_mos mos-Os-no-call "$out/no-call.c" -fno-lto -Os

build_cc() {
    local label=$1 target=$2
    shift 2
    # cl65 normally writes objects beside their sources. Use copies in the run.
    mkdir "$out/$label-src"
    cp "$src/check.c" "$src/driver.c" "$out/$label-src/"
    "$cc/cl65" -t "$target" "$@" "$out/$label-src/check.c" \
        "$out/$label-src/driver.c" -o "$out/$label"
}
for opt in default Oirs; do
    flag=()
    [[ $opt == default ]] || flag=(-Oirs)
    "$cc/cc65" -t sim65c02 "${flag[@]}" -o "$out/cc65-$opt.s" "$src/check.c"
    build_cc "cc65-$opt.sim" sim65c02 -DSIMULATED "${flag[@]}"
    timeout 15 "$cc/sim65" "$out/cc65-$opt.sim" >"$out/cc65-$opt.bin"
done

run_mame() {
    local label=$1 image=$2 frames=$3
    shift 3
    scripts/emu-run.sh -i "$image" -o "$out/$label" -f "$frames" \
        -e "A2_PROFILE=$out/$label/trace" -e A2_PROFILE_START=mark:151 \
        -e A2_PROFILE_STOP=mark:152 -e A2_PROFILE_IO=0300:20 "$@"
    test -s "$out/$label/trace"
}
if (( mame )); then
    make "$PWD/build/tools/a2disk" "$PWD/build/tools/a2test"
    docker run --rm --network none "${MAME_IMAGE:-apple2-lab:dev}" mame -version >"$out/mame-version.txt"
    for opt in 2 s; do
        "$llvm/mos-apple2-clang" -mcpu=mos65c02 -fno-lto "-O$opt" \
            "$src/check.c" "$src/driver.c" "$src/seed.s" -o "$out/mos-O$opt.sys"
        "$llvm/llvm-objdump" -d "$out/mos-O$opt.sys.elf" >"$out/mos-O$opt.dis"
        scripts/mkdisk.sh -o "$out/mos-O$opt.po" -n CMPZERO -s 140K \
            "sys:$out/mos-O$opt.sys:CMPZERO.SYSTEM"
        run_mame "mame-mos-O$opt" "$out/mos-O$opt.po" 900
    done
    build_cc cc65-Oirs.as apple2enh -C apple2enh-system.cfg -Oirs \
        -Ln "$out/cc65-Oirs.lbl"
    scripts/mkdisk.sh -o "$out/cc65-Oirs.po" -n CMPZERO -s 140K \
        "as:$out/cc65-Oirs.as:CMPZERO.SYSTEM"
    run_mame mame-cc65-Oirs "$out/cc65-Oirs.po" 900
fi

if (( $# )); then
    make maux-sdk
    MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -fno-lto -Os \
        "$src/check.c" "$src/driver.c" "$src/seed.s" -o "$out/cmpzero.maux"
    "$llvm/llvm-objdump" -d "$out/cmpzero.maux.elf" >"$out/cmpzero.maux.dis"
    sha256sum "$1" "$2" "$out/cmpzero.maux" >"$out/maux-sha256.txt"
    for patch in 0007 0008; do
        image="$out/maux-$patch.po"
        cp "$1" "$image"
        shift
        "$acx" --quiet import -d "$image" --raw -t BIN -a 0x0800 \
            --dir=BIN -n CMPZERO "$out/cmpzero.maux"
        run_mame "maux-$patch" "$image" 2200 -k $'cmpzero\r' \
            -e A2_CAPS=off -e A2_KEY_DELAY=1200
    done
fi

python3 "$src/oracle.py" "$out"

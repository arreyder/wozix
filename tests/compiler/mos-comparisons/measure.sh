#!/usr/bin/env bash
# Compare a valid timing workload and linked maux image sizes.
set -euo pipefail
cd "$(dirname "$0")/../../.."
: "${MAUX_SDK_LIB:?set to a private or read-only baseline SDK directory}"
mkdir -p build/reports
out=$(mktemp -d build/reports/mos-flag-cost.XXXXXX)
echo "$out"
llvm=${LLVM_MOS:-toolchains/.install/llvm-mos/bin}
pinned=toolchains/.install/llvm-mos/bin
src=tests/compiler/mos-cmpzero
sim="$llvm/mos-sim-clang"
exec 3>"$out/commands.log"
BASH_XTRACEFD=3
set -x
"$pinned/mos-sim-clang" -mcpu=mos65c02 -O2 -fno-lto -c \
    tests/compiler/mos-comparisons/timing.c -o "$out/timing.o"
"$pinned/mos-sim-clang" -mcpu=mos65c02 -fno-lto -c "$src/seed.s" -o "$out/seed.o"

echo 'application,option,image_bytes,sim_cycles' >"$out/cost.csv"
for opt in Os Oz O1 O2 skip; do
    flags=("-$opt")
    if [[ $opt == skip ]]; then
        flags=(-Os -mllvm '-opt-disable=mos-late-opt,MOS Late Optimizations')
    fi
    "$sim" -mcpu=mos65c02 -fno-lto "${flags[@]}" "$src/check.c" \
        "$out/timing.o" "$out/seed.o" -o "$out/timing-$opt.sim"
    read -r cycles sum failures calls < <(timeout 20 "$llvm/mos-sim" --cmos "$out/timing-$opt.sim")
    [[ $cycles =~ ^[0-9]+$ && $sum == 32896 && $failures == 128 && $calls == 128 ]]
    printf 'cmpzero-timing,%s,%s,%s\n' "$opt" "$(stat -c %s "$out/timing-$opt.sim")" "$cycles" >>"$out/cost.csv"
done

for app in ctcp anc nget ntperf rgrep msh awk; do
    extra=()
    nostdio=0
    lc=0
    case $app in
        msh) lc=1; nostdio=1; extra=(-DMSH_USE_LC) ;;
        awk) lc=1; nostdio=1; extra=(-DAWK_USE_LC) ;;
        rgrep) nostdio=1 ;;
    esac
    for opt in Os Oz O1 O2; do
        image="$out/$app-$opt.bin"
        if LLVM_MOS="$llvm" MAUX_NOSTDIO="$nostdio" MAUX_LC="$lc" sdk/maux/bin/mos-maux-clang \
            "-$opt" "${extra[@]}" -Wl,-Map="$out/$app-$opt.map" \
            -o "$image" "apps/maux/$app.c" >"$out/$app-$opt.log" 2>&1; then
            printf '%s,%s,%s,\n' "$app" "$opt" "$(stat -c %s "$image")" >>"$out/cost.csv"
            "$pinned/llvm-size" -A "$image.elf" >"$out/$app-$opt.sections"
        else
            printf '%s,%s,link_failed,\n' "$app" "$opt" >>"$out/cost.csv"
        fi
    done
done
if [[ -f $MAUX_SDK_LIB/maux.lib ]]; then
    cp apps/maux/ctcp.c "$out/ctcp-cc65.c"
    sdk/maux/bin/maux-cl65 -Oirs -o "$out/ctcp-cc65.bin" "$out/ctcp-cc65.c"
    printf 'ctcp,cc65-Oirs,%s,\n' "$(stat -c %s "$out/ctcp-cc65.bin")" >>"$out/cost.csv"
fi

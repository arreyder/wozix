#!/usr/bin/env bash
# Fixed-size pool stress on the host and a cold-start ABI probe on 65C02.
set -euo pipefail
cd "$(dirname "$0")/.."
dir=build/slab
mkdir -p "$dir"
src=(tests/test_maux_slab.c sdk/maux/common/slab.c)
flags=(-std=c11 -Wall -Wextra -Werror -iquote sdk/maux/include)
gcc "${flags[@]}" -O2 "${src[@]}" -o "$dir/host"
"$dir/host"
gcc "${flags[@]}" -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -no-pie "${src[@]}" -o "$dir/sanitize"
"$dir/sanitize"

if [[ ${1:-} == --target ]]; then
    make maux-sdk
    # cc65 places intermediate objects next to the source.
    cp tests/test_maux_slab.c "$dir/probe.c"
    sdk/maux/bin/maux-cl65 -Oirs -DSLAB_TARGET -o "$dir/cc.bin" "$dir/probe.c"
    sdk/maux/bin/mos-maux-clang -Os -DSLAB_TARGET -o "$dir/mos.bin" "$dir/probe.c"
    for f in "$dir/cc.bin" "$dir/mos.bin"; do
        wc -c "$f"
        "${A2EMU65:-../tools/a2emu65}" --load "main:0x800:$f" --pc 0x800 \
            --halt-pc 0x700 --max-cycles 2000000 --dump main:0x600:4 | tee "$f.log"
        grep -q '^HALT=HALT_PC ' "$f.log"
        grep -Fxq 'main:$0600: 00 0A 05 AA' "$f.log"
    done
fi

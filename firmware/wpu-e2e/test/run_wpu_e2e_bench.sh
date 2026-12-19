#!/bin/sh
# run_wpu_e2e_bench.sh PLAIN_BIN ASAN_BIN [A2EMU65]
#
# Reproducibility gate for the A2-1665/A2-1685 end-to-end predictive
# A/B and multi-window tables: each binary runs twice and the table and
# JSON must be byte-identical, under plain and ASan/UBSan builds. When
# A2EMU65 is given, the same run is cross-checked against the a2emu65
# cycle-accurate tool.
set -eu

plain=$1
asan=$2
tool=${3:-}
out=build/bench-e2e

mkdir -p "$out"
"$plain" > "$out/run1.txt"
"$plain" > "$out/run2.txt"
cmp "$out/run1.txt" "$out/run2.txt"
"$plain" --json > "$out/run1.json"
"$plain" --json > "$out/run2.json"
cmp "$out/run1.json" "$out/run2.json"
ASAN_OPTIONS=detect_leaks=0 "$asan" > "$out/asan1.txt"
ASAN_OPTIONS=detect_leaks=0 "$asan" > "$out/asan2.txt"
cmp "$out/asan1.txt" "$out/asan2.txt"
cmp "$out/run1.txt" "$out/asan1.txt"
ASAN_OPTIONS=detect_leaks=0 "$asan" --json > "$out/asan1.json"
ASAN_OPTIONS=detect_leaks=0 "$asan" --json > "$out/asan2.json"
cmp "$out/asan1.json" "$out/asan2.json"
cmp "$out/run1.json" "$out/asan1.json"
if [ -n "$tool" ]; then
    "$plain" --a2emu65 "$tool" > "$out/a2emu65.txt"
    # the cross-check line is the only difference from the plain table
    grep -v '^a2emu65 cross-check' "$out/a2emu65.txt" > "$out/a2emu65.filtered"
    cmp "$out/run1.txt" "$out/a2emu65.filtered"
    grep -q 'a2emu65 cross-check: .* -> exact' "$out/a2emu65.txt"
    "$plain" --a2emu65 "$tool" --json > "$out/a2emu65.json"
    sed '/"a2emu65"/d' "$out/a2emu65.json" > "$out/a2emu65.json.filtered"
    cmp "$out/run1.json" "$out/a2emu65.json.filtered"
    grep -q '"exact": true' "$out/a2emu65.json"
fi
echo "wpu-e2e-bench: PASS (reproducible x2, plain + ASan/UBSan${tool:+, a2emu65 cross-check})"

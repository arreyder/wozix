#!/bin/sh
# run_proactive_bench.sh PLAIN_BIN ASAN_BIN [A2EMU65]
#
# Reproducibility gate for the A2-1863 3-way proactive benchmark: each
# binary runs twice and the two outputs (table and JSON) must be
# byte-identical, under plain and ASan/UBSan builds, plus the a2emu65
# cycle cross-check of the native CRC32 image.
set -eu

plain=$1
asan=$2
tool=${3:-}
out=build/bench-proactive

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
if [ -n "$tool" ] && [ -x "$tool" ]; then
    ASAN_OPTIONS=detect_leaks=0 "$asan" --a2emu65 "$tool" > "$out/a2emu65.txt"
    grep -q "a2emu65 cross-check n=256: .* MATCH" "$out/a2emu65.txt"
    grep -q "a2emu65 cross-check n=2048: .* MATCH" "$out/a2emu65.txt"
    grep -q "a2emu65 cross-check n=16384: .* MATCH" "$out/a2emu65.txt"
fi
echo "proactive-bench: PASS (reproducible x2, plain + ASan/UBSan${tool:+, a2emu65 cross-check})"

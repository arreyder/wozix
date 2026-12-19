#!/bin/sh
# run_reducer_bench.sh PLAIN_BIN ASAN_BIN [A2EMU65]
#
# Reproducibility gate for the streaming-reducer A/B: each binary runs
# twice and the two outputs (table and JSON) must be byte-identical,
# under plain and ASan/UBSan builds, plus the a2emu65 cycle cross-check.
set -eu

plain=$1
asan=$2
tool=${3:-}
out=build/bench-reducer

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
    ASAN_OPTIONS=detect_leaks=0 "$asan" --a2emu65 "$tool" --json > "$out/a2emu65.json"
    cmp "$out/run1.json" "$out/a2emu65.json"
fi
echo "reducer-bench: PASS (reproducible x2, plain + ASan/UBSan${tool:+, a2emu65 cross-check})"

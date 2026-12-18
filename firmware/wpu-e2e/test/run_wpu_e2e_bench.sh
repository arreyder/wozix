#!/bin/sh
# run_wpu_e2e_bench.sh PLAIN_BIN ASAN_BIN
#
# Reproducibility gate for the A2-1665 end-to-end predictive-offload A/B:
# each binary runs twice and the table and JSON must be byte-identical,
# under plain and ASan/UBSan builds.
set -eu

plain=$1
asan=$2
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
echo "wpu-e2e-bench: PASS (reproducible x2, plain + ASan/UBSan)"

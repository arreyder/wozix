#!/bin/sh
# run_passive_tap.sh PLAIN_BIN ASAN_BIN [A2EMU65] [CORPUS_FILE_OR_DIR ...]
#
# Reproducibility + cross-validation gate for the passive tap (A2-1862):
#
#   1. plain build runs twice and the outputs are byte-identical;
#   2. ASan/UBSan build runs twice and matches the plain output;
#   3. golden vectors are emitted twice byte-identically and replayed
#      through --check-vectors;
#   4. every retained a2trace_v1 corpus file is replayed and must
#      re-encode byte-identically;
#   5. when A2EMU65 is given, the fixture's oracle fetch sequence is
#      compared against `a2emu65 --trace` on the same program image.
set -eu

plain=$1
asan=$2
shift 2
tool=""
corpus=""
for a in "$@"; do
    if [ -x "$a" ] && [ -z "$tool" ]; then
        tool=$a
    else
        corpus="$corpus $a"
    fi
done

out=build/passive-tap
mkdir -p "$out"

"$plain" > "$out/plain1.txt"
"$plain" > "$out/plain2.txt"
cmp "$out/plain1.txt" "$out/plain2.txt"
ASAN_OPTIONS=detect_leaks=0 "$asan" > "$out/asan1.txt"
ASAN_OPTIONS=detect_leaks=0 "$asan" > "$out/asan2.txt"
cmp "$out/asan1.txt" "$out/asan2.txt"
cmp "$out/plain1.txt" "$out/asan1.txt"

"$plain" --emit-vectors "$out/vectors1.txt" > "$out/vec1.txt"
"$plain" --emit-vectors "$out/vectors2.txt" > "$out/vec2.txt"
cmp "$out/vectors1.txt" "$out/vectors2.txt"
cmp "$out/vec1.txt" "$out/vec2.txt"
"$plain" --check-vectors "$out/vectors1.txt" > "$out/vec-check.txt"

corpus_args=""
for f in $corpus; do
    if [ -f "$f" ]; then
        corpus_args="$corpus_args --corpus $f"
    elif [ -d "$f" ]; then
        for g in "$f"/*.a2tr; do
            [ -f "$g" ] && corpus_args="$corpus_args --corpus $g"
        done
    fi
done
corpus_note=""
if [ -n "$corpus_args" ]; then
    # shellcheck disable=SC2086
    "$plain" $corpus_args > "$out/corpus-plain.txt"
    # shellcheck disable=SC2086
    ASAN_OPTIONS=detect_leaks=0 "$asan" $corpus_args > "$out/corpus-asan.txt"
    cmp "$out/corpus-plain.txt" "$out/corpus-asan.txt"
    corpus_note=", corpus re-encode"
fi

tool_note=""
if [ -n "$tool" ] && [ -x "$tool" ]; then
    "$plain" --dump-program2 "$out/prog2.bin" \
        --emit-fetches "$out/fetches-test.txt" > /dev/null
    "$tool" --load main:0x300:"$out/prog2.bin" --pc 0x300 --halt-pc 0x780 \
        --max-cycles 200 --trace 2>/dev/null \
        | awk '{print $2}' | sed 's/^\$//' | tr 'A-F' 'a-f' \
        | grep -E '^[0-9a-f]{4}$' > "$out/fetches-emu65.txt"
    cmp "$out/fetches-test.txt" "$out/fetches-emu65.txt"
    tool_note=", a2emu65 fetch parity"
fi

echo "passive-tap: PASS (reproducible x2, plain + ASan/UBSan${corpus_note}${tool_note})"

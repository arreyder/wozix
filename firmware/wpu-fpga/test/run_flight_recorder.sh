#!/bin/sh
# run_flight_recorder.sh PLAIN_BIN ASAN_BIN A2TRACE_BIN [MAME_TRACE]
#
# Reproducibility + oracle gate for the GitHub #51 flight recorder
# (A2-3799, built on the GitHub #18 passive tap):
#   1. plain model runs twice, byte-identical output;
#   2. ASan/UBSan model runs twice, byte-identical and equals plain;
#   3. a2trace hwprofile/hwcrash are deterministic on a generated scene;
#   4. MAME 0.285 proftest.trace conversion is checked against an
#      independent Python oracle (check_flight_recorder_mame.py).
set -eu

plain=$1
asan=$2
a2trace=$3
mame_trace=${4:-../../internal/prof/testdata/proftest.trace}

out=build/flight-recorder
rm -rf "$out"
mkdir -p "$out"

"$plain" > "$out/plain1.txt"
"$plain" > "$out/plain2.txt"
cmp "$out/plain1.txt" "$out/plain2.txt"
ASAN_OPTIONS=detect_leaks=0 "$asan" > "$out/asan1.txt"
ASAN_OPTIONS=detect_leaks=0 "$asan" > "$out/asan2.txt"
cmp "$out/asan1.txt" "$out/asan2.txt"
cmp "$out/plain1.txt" "$out/asan1.txt"

"$a2trace" gen "$out/slot-io.a2tr" --scene slot-io > /dev/null
"$a2trace" hwprofile "$out/slot-io.a2tr" --top 4 --sync-source emu-oracle \
    > "$out/profile1.txt"
"$a2trace" hwprofile "$out/slot-io.a2tr" --top 4 --sync-source emu-oracle \
    > "$out/profile2.txt"
cmp "$out/profile1.txt" "$out/profile2.txt"
"$a2trace" hwprofile "$out/slot-io.a2tr" --json --top 4 \
    > "$out/profile1.json"
"$a2trace" hwprofile "$out/slot-io.a2tr" --json --top 4 \
    > "$out/profile2.json"
cmp "$out/profile1.json" "$out/profile2.json"
"$a2trace" gen "$out/irq.a2tr" --scene irq-rti > /dev/null
"$a2trace" hwcrash "$out/irq.a2tr" --before 2 --after 2 > "$out/crash1.txt"
"$a2trace" hwcrash "$out/irq.a2tr" --before 2 --after 2 > "$out/crash2.txt"
cmp "$out/crash1.txt" "$out/crash2.txt"

python3 -I -B test/check_flight_recorder_mame.py \
    "$a2trace" "$mame_trace" "$out/mame"

echo "flight-recorder: PASS (reproducible x2, plain + ASan/UBSan, MAME oracle)"

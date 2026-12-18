#!/bin/sh
# a2trace CLI end-to-end gate: deterministic generation, strict
# verify/info, byte-identical import, text export and malformed-file
# verdicts. The C fuzz test covers the full mutation matrix; this gate
# proves the CLI wiring around it.
#
# usage: run_cli_e2e.sh <a2trace-binary> <workdir>
set -eu

BIN=${1:?usage: run_cli_e2e.sh <a2trace-binary> <workdir>}
WORK=${2:?usage: run_cli_e2e.sh <a2trace-binary> <workdir>}

fail() {
    echo "cli-e2e: FAIL $*" >&2
    exit 1
}

rm -rf "$WORK"
mkdir -p "$WORK"

"$BIN" --help >/dev/null || fail "--help exit"
if "$BIN" nope >/dev/null 2>&1; then
    fail "unknown command accepted"
fi

# Deterministic generation + strict verify + info.
for scene in all slot-io lc-bank irq-rti overrun; do
    "$BIN" gen "$WORK/$scene.a2tr" --scene "$scene" >"$WORK/$scene.gen"
    "$BIN" gen "$WORK/$scene.2.a2tr" --scene "$scene" >/dev/null
    cmp -s "$WORK/$scene.a2tr" "$WORK/$scene.2.a2tr" ||
        fail "gen not deterministic: $scene"
    "$BIN" verify "$WORK/$scene.a2tr" >"$WORK/$scene.ver" ||
        fail "verify $scene"
    grep -q '^verdict=ok ' "$WORK/$scene.ver" || fail "verdict line: $scene"
    "$BIN" info "$WORK/$scene.a2tr" >"$WORK/$scene.info" ||
        fail "info $scene"
    grep -q '^verdict=ok framing=ok$' "$WORK/$scene.info" ||
        fail "info verdict: $scene"
done

# Scene content assertions.
grep -q 'irq_to_rti=valid' "$WORK/irq-rti.info" || fail "irq scene pair"
grep -q 'rti_fetches=1' "$WORK/irq-rti.info" || fail "irq scene RTI count"
grep -q 'marker_records=3' "$WORK/overrun.info" || fail "overrun markers"
grep -q 'overflow_markers=2' "$WORK/overrun.info" || fail "overrun count"
grep -q 'softswitch_transitions=' "$WORK/lc-bank.info" ||
    fail "transitions key"
grep -q 'c0xx_hist=[0-9]' "$WORK/slot-io.info" || fail "histogram key"

# Wraparound + drop counter.
"$BIN" gen "$WORK/wrap.a2tr" --scene dma-wrap --capacity 64 --records 200 \
    >"$WORK/wrap.gen"
grep -q 'captured=64' "$WORK/wrap.gen" || fail "wrap capture counter"
grep -q 'offered=200 dropped=136' "$WORK/wrap.gen" || fail "wrap drop counter"
"$BIN" info "$WORK/wrap.a2tr" >"$WORK/wrap.info" || fail "wrap info"
grep -q 'records=64 ' "$WORK/wrap.info" || fail "wrap info records"
grep -q 'dropped=136' "$WORK/wrap.info" || fail "wrap info drop"

# Import must re-encode byte-identically, including drop/trigger and
# wrap headers (the wrap file carries dropped=136 with 64 records).
for f in all wrap overrun; do
    "$BIN" import "$WORK/$f.a2tr" --out "$WORK/$f.reenc" >"$WORK/$f.import" ||
        fail "import $f"
    cmp -s "$WORK/$f.a2tr" "$WORK/$f.reenc" ||
        fail "import not byte-identical: $f"
    grep -q 'byte-identical=1' "$WORK/$f.import" || fail "import flag: $f"
done

# Export text form.
"$BIN" export "$WORK/lc-bank.a2tr" --out "$WORK/lc-bank.txt" ||
    fail "export"
grep -q '^record 0 abs=' "$WORK/lc-bank.txt" || fail "export record line"
grep -q '^records=' "$WORK/lc-bank.txt" || fail "export trailer"

# Malformed-file verdicts through the CLI.
mutate() { # file offset byte
    printf "\\$(printf '%03o' "$3")" | dd of="$1" bs=1 seek="$2" \
        conv=notrunc 2>/dev/null
}

cp "$WORK/all.a2tr" "$WORK/bad-magic.a2tr"
mutate "$WORK/bad-magic.a2tr" 0 0
if "$BIN" verify "$WORK/bad-magic.a2tr" >"$WORK/bad-magic.ver" 2>&1; then
    fail "bad magic accepted"
fi
grep -q '^verdict=fail:bad-magic' "$WORK/bad-magic.ver" ||
    fail "bad magic verdict"

cp "$WORK/all.a2tr" "$WORK/bad-reserved.a2tr"
mutate "$WORK/bad-reserved.a2tr" 10 1
if "$BIN" verify "$WORK/bad-reserved.a2tr" >"$WORK/bad-reserved.ver" 2>&1; then
    fail "bad reserved accepted"
fi
grep -q '^verdict=fail:bad-reserved' "$WORK/bad-reserved.ver" ||
    fail "bad reserved verdict"

size=$(wc -c < "$WORK/all.a2tr")
head -c $((size - 4)) "$WORK/all.a2tr" > "$WORK/trunc.a2tr"
if "$BIN" verify "$WORK/trunc.a2tr" >"$WORK/trunc.ver" 2>&1; then
    fail "truncation accepted"
fi
grep -q '^verdict=fail:trunc-record' "$WORK/trunc.ver" ||
    fail "trunc verdict"

echo "cli-e2e: PASS ($WORK)"

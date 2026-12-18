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

# --- stats (A2-1593) ---------------------------------------------------
echo "== a2trace stats (human, --json, empty, --top) =="
"$BIN" stats "$WORK/slot-io.a2tr" >"$WORK/slot-io.stats" ||
    fail "stats human"
grep -q '^stats file=.* records=128 opcode_fetches=64$' "$WORK/slot-io.stats" ||
    fail "stats summary line"
grep -q '^c0xx_reads=30 c0xx_writes=25$' "$WORK/slot-io.stats" ||
    fail "stats c0xx totals"
grep -q '^slot 0 reads=5 writes=0$' "$WORK/slot-io.stats" ||
    fail "stats slot0 reads"
grep -q '^slot 1 reads=0 writes=20$' "$WORK/slot-io.stats" ||
    fail "stats slot1 writes"
grep -q '^irq_events=0 irq_rti_count=0 ' "$WORK/slot-io.stats" ||
    fail "stats no-irq zero aggregate"
grep -q '^top_pc 0x0300 ' "$WORK/slot-io.stats" || fail "stats top pc"

"$BIN" stats --json "$WORK/slot-io.a2tr" >"$WORK/slot-io.json" ||
    fail "stats json"
grep -q '"records":128,"opcode_fetches":64' "$WORK/slot-io.json" ||
    fail "stats json summary"
grep -q '"slot_reads":\[5,0,0,0,0,0,0,0\]' "$WORK/slot-io.json" ||
    fail "stats json slot reads"
grep -q '"slot_writes":\[0,20,0,0,0,0,0,0\]' "$WORK/slot-io.json" ||
    fail "stats json slot writes"
grep -q '"top_pcs":\[{"pc":"0x0300",' "$WORK/slot-io.json" ||
    fail "stats json top pcs"

"$BIN" stats "$WORK/irq-rti.a2tr" >"$WORK/irq.stats" || fail "stats irq"
grep -q '^irq_events=8 irq_rti_count=1 irq_rti_min=29 irq_rti_max=29 irq_rti_mean=29$' \
    "$WORK/irq.stats" || fail "stats irq/rti aggregate"
"$BIN" stats --json "$WORK/irq-rti.a2tr" |
    grep -q '"irq_rti_count":1,"irq_rti_min":29,"irq_rti_max":29,"irq_rti_mean":29' ||
    fail "stats json irq aggregate"

"$BIN" gen "$WORK/empty.a2tr" --scene empty >/dev/null
"$BIN" stats "$WORK/empty.a2tr" >"$WORK/empty.stats" || fail "stats empty"
grep -q '^stats file=.* records=0 opcode_fetches=0$' "$WORK/empty.stats" ||
    fail "stats empty summary"
grep -q '^irq_events=0 irq_rti_count=0 ' "$WORK/empty.stats" ||
    fail "stats empty irq"
"$BIN" stats --json --top 3 "$WORK/empty.a2tr" |
    grep -q '"top_pcs":\[\]}' || fail "stats json empty top"
"$BIN" stats -h >/dev/null || fail "stats -h exit"
"$BIN" stats --help >/dev/null || fail "stats --help exit"

# --- diff (A2-1593) ----------------------------------------------------
echo "== a2trace diff (identical, record/header divergence, invalid) =="
"$BIN" diff "$WORK/slot-io.a2tr" "$WORK/slot-io.2.a2tr" >"$WORK/diff.same" ||
    fail "diff identical exit"
grep -q '^diff=identical files=.* records=128 crc32_a=e82d4e6b crc32_b=e82d4e6b$' \
    "$WORK/diff.same" || fail "diff identical line"

cp "$WORK/slot-io.a2tr" "$WORK/slot-io.div.a2tr"
mutate "$WORK/slot-io.div.a2tr" $((48 + 6)) 255
if "$BIN" diff "$WORK/slot-io.a2tr" "$WORK/slot-io.div.a2tr" \
    >"$WORK/diff.div" 2>&1; then
    fail "record divergence exited 0"
fi
grep -q '^diff=divergent files=.* records=128 first_index=0 ' "$WORK/diff.div" ||
    fail "diff first divergence index"
grep -q '^  a: delta=0 addr=0x0300 data=0xad flags=0x02$' "$WORK/diff.div" ||
    fail "diff a-side fields"
grep -q '^  b: delta=0 addr=0x0300 data=0xff flags=0x02$' "$WORK/diff.div" ||
    fail "diff b-side fields"

if "$BIN" diff "$WORK/slot-io.a2tr" "$WORK/irq-rti.a2tr" \
    >"$WORK/diff.hdr" 2>&1; then
    fail "header divergence exited 0"
fi
grep -q '^diff=divergent reason=header ' "$WORK/diff.hdr" ||
    fail "diff header reason"

head -c 20 "$WORK/slot-io.a2tr" >"$WORK/trunc20.a2tr"
if "$BIN" diff "$WORK/slot-io.a2tr" "$WORK/trunc20.a2tr" \
    >"$WORK/diff.inv" 2>&1; then
    fail "invalid diff exited 0"
fi
grep -q '^diff=invalid file=.* reason=trunc-header$' "$WORK/diff.inv" ||
    fail "diff invalid verdict"
if "$BIN" stats "$WORK/trunc20.a2tr" >/dev/null 2>&1; then
    fail "stats accepted a truncated file"
fi
if "$BIN" stats >/dev/null 2>&1; then
    fail "stats without a file exited 0"
fi
"$BIN" diff -h >/dev/null || fail "diff -h exit"

echo "cli-e2e: PASS ($WORK)"

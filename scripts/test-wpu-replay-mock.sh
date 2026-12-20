#!/bin/bash
# A2-2221: HOST gate for the WPU trace/corpus replay `--mock` harness
# (cmd/a2wpuhil --mock -replay, internal/wpuhil mock + replay). No device
# is opened (never /dev/ttyACM*, never /dev/ttyUSB*), no MAME boot.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd) || exit 1
cd "$ROOT" || exit 1
fail() { echo "FAIL: $*" >&2; exit 1; }
export GOFLAGS="${GOFLAGS:--buildvcs=false}"
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$ROOT/build/go-target}"
case "$(realpath -m "$CARGO_TARGET_DIR")" in
    /tmp|/tmp/*) fail "CARGO_TARGET_DIR under /tmp" ;;
esac
export GOCACHE="${GOCACHE:-$CARGO_TARGET_DIR/gocache}"
export GOPATH="${GOPATH:-$CARGO_TARGET_DIR/gopath}"
export GOTMPDIR="${GOTMPDIR:-$CARGO_TARGET_DIR/tmp}"
export TMPDIR="${TMPDIR:-$CARGO_TARGET_DIR/tmp}"
mkdir -p "$GOCACHE" "$GOPATH" "$GOTMPDIR" "$TMPDIR" || fail "create Go work dirs"
export CCACHE_DISABLE=1

go vet ./internal/wpuhil ./cmd/a2wpuhil || fail "go vet"
[ -z "$(gofmt -l internal/wpuhil cmd/a2wpuhil)" ] || fail "gofmt"
go test ./internal/wpuhil/ -run 'TestReplay|TestMock|TestLoadCorpus' -count=1 -v 2>&1 | tail -30
[ "${PIPESTATUS[0]}" -eq 0 ] || fail "go test replay/mock"

OUT="$(mktemp -d "${TMPDIR}/a2wpu-replay.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
go build -buildvcs=false -o "$OUT/a2wpuhil" ./cmd/a2wpuhil || fail "build a2wpuhil"

"$OUT/a2wpuhil" --mock -replay builtin >"$OUT/run1.txt" 2>&1 || { cat "$OUT/run1.txt"; fail "builtin replay"; }
"$OUT/a2wpuhil" --mock -replay internal/wpuhil/testdata/replay_corpus.json >"$OUT/run2.txt" 2>&1 \
  || { cat "$OUT/run2.txt"; fail "file corpus replay"; }
"$OUT/a2wpuhil" --mock -replay builtin >"$OUT/run3.txt" 2>&1 || fail "builtin replay rerun"
# Determinism: strip only the timing fields, the rest must be identical.
sed 's/ elapsed_ms=[0-9]*//; s/elapsed_ms=[0-9]*/elapsed_ms=X/' "$OUT/run1.txt" >"$OUT/n1.txt"
sed 's/ elapsed_ms=[0-9]*//; s/elapsed_ms=[0-9]*/elapsed_ms=X/' "$OUT/run3.txt" >"$OUT/n3.txt"
diff "$OUT/n1.txt" "$OUT/n3.txt" || fail "replay not deterministic"
grep -q "RESULT PASS" "$OUT/run1.txt" || fail "builtin RESULT"
grep -q "0xCBF43926\|2639f4cb" "$OUT/run1.txt" || fail "crc32 vector missing"
grep -q "RESULT PASS" "$OUT/run2.txt" || fail "file RESULT"

# Multi-operation trace slice: two independent load -> execute -> verify ->
# unload lifecycles, deterministic CLI output and deterministic register trace.
MULTI=internal/wpuhil/testdata/replay_multiops_corpus.json
"$OUT/a2wpuhil" --mock -replay "$MULTI" -trace "$OUT/trace1.txt" >"$OUT/run4.txt" 2>&1 \
  || { cat "$OUT/run4.txt"; fail "multi-op corpus replay"; }
"$OUT/a2wpuhil" --mock -replay "$MULTI" -trace "$OUT/trace2.txt" >"$OUT/run5.txt" 2>&1 \
  || { cat "$OUT/run5.txt"; fail "multi-op corpus rerun"; }
sed 's/ elapsed_ms=[0-9]*//; s/elapsed_ms=[0-9]*/elapsed_ms=X/' "$OUT/run4.txt" >"$OUT/n4.txt"
sed 's/ elapsed_ms=[0-9]*//; s/elapsed_ms=[0-9]*/elapsed_ms=X/' "$OUT/run5.txt" >"$OUT/n5.txt"
diff "$OUT/n4.txt" "$OUT/n5.txt" || fail "multi-op replay not deterministic"
grep -q "^REPLAY corpus=file-multiops steps=.*pass=.*fail=0 " "$OUT/run4.txt" \
  || fail "multi-op REPLAY summary"
grep -q "^RESULT PASS$" "$OUT/run4.txt" || fail "multi-op RESULT"
if grep -q '^STEP .* FAIL ' "$OUT/run4.txt"; then
  cat "$OUT/run4.txt"
  fail "multi-op step failed"
fi
for step in load_a_begin load_a_end exec_a_123456789 load_b_begin load_b_end \
            exec_b_fox unload_a unload_b list_empty; do
  grep -q "^STEP $step PASS " "$OUT/run4.txt" || fail "multi-op step $step missing"
done
[ -s "$OUT/trace1.txt" ] || fail "register trace is empty"
cmp "$OUT/trace1.txt" "$OUT/trace2.txt" || fail "register trace not deterministic"
grep -q '^W 6 ' "$OUT/trace1.txt" || fail "trace lacks TX writes"
grep -q '^R 8 ' "$OUT/trace1.txt" || fail "trace lacks RX count reads"

# Safety: --mock must refuse a device, and bench serial is never a backend.
"$OUT/a2wpuhil" --mock -device /dev/ttyACM0 -replay builtin >/dev/null 2>&1
[ $? -eq 2 ] || fail "--mock with -device not refused (rc2)"
"$OUT/a2wpuhil" -dir "$OUT/hil" -device /dev/ttyUSB0 >/dev/null 2>&1
[ $? -eq 1 ] || fail "ttyUSB0 not refused (rc1)"
"$OUT/a2wpuhil" -replay builtin >/dev/null 2>&1
[ $? -eq 2 ] || fail "-replay without -mock/-device not refused (rc2)"

echo "PASS test-wpu-replay-mock (builtin+file+multiops corpora, deterministic CLI+trace, mock/device refusals)"
cat "$OUT/run1.txt"

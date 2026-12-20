#!/bin/bash
# A2-2221: HOST gate for the WPU trace/corpus replay `--mock` harness
# (cmd/a2wpuhil --mock -replay, internal/wpuhil mock + replay). No device
# is opened (never /dev/ttyACM*, never /dev/ttyUSB*), no MAME boot.
set -u
cd "$(dirname "$0")/.." || exit 1
fail() { echo "FAIL: $*" >&2; exit 1; }
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-~/wozix/worktrees/.cargo-target/agent-5}"
[ "${CARGO_TARGET_DIR#/tmp/}" = "$CARGO_TARGET_DIR" ] || fail "CARGO_TARGET_DIR under /tmp"
export GOCACHE="${GOCACHE:-$CARGO_TARGET_DIR/gocache}"
export CCACHE_DISABLE=1

go vet ./internal/wpuhil ./cmd/a2wpuhil || fail "go vet"
[ -z "$(gofmt -l internal/wpuhil cmd/a2wpuhil)" ] || fail "gofmt"
go test ./internal/wpuhil/ -run 'TestReplay|TestMock|TestLoadCorpus' -count=1 -v 2>&1 | tail -30
[ "${PIPESTATUS[0]}" -eq 0 ] || fail "go test replay/mock"

OUT="$(mktemp -d "${TMPDIR:-/tmp}/a2wpu-replay.XXXXXX")"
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

# Safety: --mock must refuse a device, and bench serial is never a backend.
"$OUT/a2wpuhil" --mock -device /dev/ttyACM0 -replay builtin >/dev/null 2>&1
[ $? -eq 2 ] || fail "--mock with -device not refused (rc2)"
"$OUT/a2wpuhil" -dir "$OUT/hil" -device /dev/ttyUSB0 >/dev/null 2>&1
[ $? -eq 1 ] || fail "ttyUSB0 not refused (rc1)"
"$OUT/a2wpuhil" -replay builtin >/dev/null 2>&1
[ $? -eq 2 ] || fail "-replay without -mock/-device not refused (rc2)"

echo "PASS test-wpu-replay-mock (builtin+file corpora, deterministic, mock/device refusals)"
cat "$OUT/run1.txt"

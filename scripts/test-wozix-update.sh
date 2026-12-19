#!/usr/bin/env bash
# A2-2021: HOST test for tools/wozix-update.py -- signed A/B Drive-4 manifests.
#
# HOST only: 0 MAME, 0 Docker, 0 serial.  Synthetic 16 MiB images and temp
# Ed25519 keys; every scratch file lives under one mktemp dir removed by the
# EXIT trap.  Positive pack/verify/diff plus fail-closed negatives: bit flip,
# truncated image, wrong key, unit 1 (A2BENCH), missing chunk, tampered
# signed manifest.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
TOOL="$ROOT/tools/wozix-update.py"
WORK=$(mktemp -d "${TMPDIR:-/tmp}/wozix-update-test.XXXXXX")
trap 'rm -rf "$WORK"' EXIT INT TERM

if ! command -v openssl >/dev/null 2>&1; then
    echo "test-wozix-update: SKIP (no openssl for Ed25519)"
    exit 0
fi

CHECKS=0
FAILED=0
ok()  { CHECKS=$((CHECKS + 1)); echo "  ok   $1"; }
bad() { CHECKS=$((CHECKS + 1)); FAILED=$((FAILED + 1)); echo "  FAIL $1"; }
expect_rc() { [ "$2" = "$1" ] && ok "$3" || bad "$3 (rc=$2 want=$1)"; }

run() { set +e; "$@" >"$WORK/stdout" 2>"$WORK/stderr"; RC=$?; set -e; }

# --- deterministic synthetic 16 MiB image ---------------------------------
python3 - "$WORK/old.hdv" <<'PY'
import hashlib, sys
size, cs = 16_777_216, 65_536
with open(sys.argv[1], "wb") as fh:
    for i in range(size // cs):
        fh.write(hashlib.sha256(b"wozix-a2-2021-%d" % i).digest() * (cs // 32))
PY
cp "$WORK/old.hdv" "$WORK/new.hdv"
python3 - "$WORK/new.hdv" <<'PY'
import sys
with open(sys.argv[1], "r+b") as fh:      # two changed chunks: 0 and 1
    fh.seek(1000);  fh.write(b"\xff" * 16)
    fh.seek(70_000); fh.write(b"\x00" * 8)
PY

# --- keys ------------------------------------------------------------------
openssl genpkey -algorithm ED25519 -out "$WORK/k1.pem" 2>/dev/null
openssl pkey -in "$WORK/k1.pem" -pubout -out "$WORK/k1.pub" 2>/dev/null
openssl genpkey -algorithm ED25519 -out "$WORK/k2.pem" 2>/dev/null
openssl pkey -in "$WORK/k2.pem" -pubout -out "$WORK/k2.pub" 2>/dev/null

# --- 1. pack (signed) ------------------------------------------------------
echo "== pack / verify =="
run python3 "$TOOL" pack --image "$WORK/old.hdv" --commit "$(printf 'a%.0s' {1..40})" \
    --source-date-epoch 1766000000 --version 1.0.0 --signing-key "$WORK/k1.pem" \
    --out "$WORK/old.json"
expect_rc 0 "$RC" "pack signed manifest"
python3 - "$WORK/old.json" <<'PY' && ok "manifest schema: unit 4, 16 MiB, 256 chunks, signed" || bad "manifest schema"
import json, sys
m = json.load(open(sys.argv[1]))
assert m["schema"] == "wozix-update/manifest/1"
assert m["target"] == {"unit": 4, "device": "drive4"}
assert m["image"]["size"] == 16_777_216 and len(m["chunks"]) == 256
assert m["chunks"][0]["offset"] == 0 and m["chunks"][255]["offset"] == 255 * 65_536
assert m["signature"]["alg"] == "ed25519"
assert m["release"]["commit"] == "a" * 40 and m["release"]["source_date_epoch"] == 1766000000
PY

# deterministic: the same inputs and key give byte-identical bytes (Ed25519 is deterministic)
run python3 "$TOOL" pack --image "$WORK/old.hdv" --commit "$(printf 'a%.0s' {1..40})" \
    --source-date-epoch 1766000000 --version 1.0.0 --signing-key "$WORK/k1.pem" \
    --out "$WORK/old2.json"
cmp -s "$WORK/old.json" "$WORK/old2.json" && ok "pack is byte-deterministic" || bad "pack is byte-deterministic"

run python3 "$TOOL" verify --manifest "$WORK/old.json" --image "$WORK/old.hdv" --pubkey "$WORK/k1.pub"
expect_rc 0 "$RC" "verify signed manifest (correct key)"
grep -q "verify: OK" "$WORK/stdout" && ok "verify prints OK summary" || bad "verify prints OK summary"

# --- 2. unsigned policy ----------------------------------------------------
echo "== unsigned policy =="
run python3 "$TOOL" pack --image "$WORK/old.hdv" --commit "$(printf 'a%.0s' {1..40})" \
    --source-date-epoch 1766000000 --out "$WORK/unsigned.json"
expect_rc 0 "$RC" "pack unsigned manifest"
run python3 "$TOOL" verify --manifest "$WORK/unsigned.json" --image "$WORK/old.hdv" --allow-unsigned
expect_rc 0 "$RC" "verify unsigned with --allow-unsigned"
run python3 "$TOOL" verify --manifest "$WORK/unsigned.json" --image "$WORK/old.hdv"
expect_rc 1 "$RC" "verify unsigned without --allow-unsigned fails"
run python3 "$TOOL" verify --manifest "$WORK/unsigned.json" --image "$WORK/old.hdv" --pubkey "$WORK/k1.pub"
expect_rc 1 "$RC" "verify unsigned with --pubkey fails"
run python3 "$TOOL" verify --manifest "$WORK/old.json" --image "$WORK/old.hdv"
expect_rc 1 "$RC" "verify signed without --pubkey fails"

# --- 3. fail-closed image and key checks -----------------------------------
echo "== fail-closed negatives =="
cp "$WORK/old.hdv" "$WORK/flip.hdv"
python3 - "$WORK/flip.hdv" <<'PY'
import sys
p = sys.argv[1]
with open(p, "r+b") as fh:
    fh.seek(4_000_000)
    b = fh.read(1)[0]
    fh.seek(4_000_000)
    fh.write(bytes([b ^ 0xFF]))
PY
run python3 "$TOOL" verify --manifest "$WORK/old.json" --image "$WORK/flip.hdv" --pubkey "$WORK/k1.pub"
expect_rc 1 "$RC" "bit flip fails whole-image SHA-256"

head -c 16777215 "$WORK/old.hdv" > "$WORK/trunc.hdv"
run python3 "$TOOL" verify --manifest "$WORK/old.json" --image "$WORK/trunc.hdv" --pubkey "$WORK/k1.pub"
expect_rc 1 "$RC" "truncated image fails size check"

run python3 "$TOOL" verify --manifest "$WORK/old.json" --image "$WORK/old.hdv" --pubkey "$WORK/k2.pub"
expect_rc 1 "$RC" "wrong key fails"

run python3 "$TOOL" pack --image "$WORK/old.hdv" --commit "$(printf 'a%.0s' {1..40})" \
    --source-date-epoch 1766000000 --unit 1 --out "$WORK/unit1.json"
expect_rc 1 "$RC" "pack refuses unit 1 (A2BENCH)"
grep -qi "A2BENCH" "$WORK/stderr" && ok "pack unit-1 refusal names A2BENCH" || bad "pack unit-1 refusal names A2BENCH"

python3 - "$WORK/old.json" "$WORK/unit1-tampered.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
m["target"]["unit"] = 1
json.dump(m, open(sys.argv[2], "w"))
PY
run python3 "$TOOL" verify --manifest "$WORK/unit1-tampered.json" --image "$WORK/old.hdv" --allow-unsigned
expect_rc 1 "$RC" "verify refuses a tampered unit 1"

python3 - "$WORK/old.json" "$WORK/missing-chunk.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
del m["chunks"][5]
json.dump(m, open(sys.argv[2], "w"))
PY
run python3 "$TOOL" verify --manifest "$WORK/missing-chunk.json" --image "$WORK/old.hdv" --allow-unsigned
expect_rc 1 "$RC" "verify rejects a missing chunk (coverage gap)"

python3 - "$WORK/old.json" "$WORK/chunkbad.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
m["chunks"][3]["sha256"] = "0" * 64   # whole-image digest still matches
m.pop("signature", None)
json.dump(m, open(sys.argv[2], "w"))
PY
run python3 "$TOOL" verify --manifest "$WORK/chunkbad.json" --image "$WORK/old.hdv" --allow-unsigned
expect_rc 1 "$RC" "per-chunk SHA-256 mismatch fails (whole image matches)"

python3 - "$WORK/old.json" "$WORK/tampered.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
m["release"]["version"] = "9.9.9"          # body change, old signature kept
json.dump(m, open(sys.argv[2], "w"))
PY
run python3 "$TOOL" verify --manifest "$WORK/tampered.json" --image "$WORK/old.hdv" --pubkey "$WORK/k1.pub"
expect_rc 1 "$RC" "tampered signed manifest fails Ed25519"

# --- 4. diff ---------------------------------------------------------------
echo "== diff =="
run python3 "$TOOL" pack --image "$WORK/new.hdv" --commit "$(printf 'b%.0s' {1..40})" \
    --source-date-epoch 1766000100 --signing-key "$WORK/k1.pem" --out "$WORK/new.json"
expect_rc 0 "$RC" "pack new manifest"
run python3 "$TOOL" diff --old "$WORK/old.json" --new "$WORK/new.json" --json
expect_rc 0 "$RC" "diff manifests"
python3 - "$WORK/stdout" <<'PY' && ok "diff reports exactly 2 changed chunks" || bad "diff changed chunks"
import json, sys
d = json.load(open(sys.argv[1]))
assert d["changed_chunks"] == 2 and d["changed_chunk_indices"] == [0, 1], d
assert d["total_chunks"] == 256 and d["full_blocks"] == 32768
PY
run python3 "$TOOL" diff --old "$WORK/old.json" --new "$WORK/new.json" \
    --old-image "$WORK/old.hdv" --new-image "$WORK/new.hdv" --json
expect_rc 0 "$RC" "diff with images"
python3 - "$WORK/stdout" <<'PY' && ok "diff reports 2 changed 512-B blocks and the delta speedup" || bad "diff changed blocks"
import json, sys
d = json.load(open(sys.argv[1]))
assert d["changed_blocks"] == 2 and d["delta_speedup"] == 16384.0, d
assert d["changed_block_ranges"] == [[1, 1], [136, 136]], d
PY

# --- 5. deterministic rerun of the tool ------------------------------------
echo "== determinism =="
run python3 "$TOOL" verify --manifest "$WORK/old.json" --image "$WORK/old.hdv" --pubkey "$WORK/k1.pub"
cp "$WORK/stdout" "$WORK/verify-run1.out"
run python3 "$TOOL" verify --manifest "$WORK/old.json" --image "$WORK/old.hdv" --pubkey "$WORK/k1.pub"
cmp -s "$WORK/verify-run1.out" "$WORK/stdout" && ok "verify output is byte-identical across two runs" || bad "verify output deterministic"

echo "== checks: $CHECKS, failures: $FAILED =="
if [ "$FAILED" = 0 ]; then
    echo "test-wozix-update: PASS"
    exit 0
fi
echo "test-wozix-update: FAIL ($FAILED)" >&2
exit 1

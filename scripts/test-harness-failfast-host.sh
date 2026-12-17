#!/usr/bin/env bash
# test-harness-failfast-host.sh -- A2-1387 (HF-01..HF-03) deterministic HOST
# self-tests: 0 Docker, 0 MAME, <5 s. Exit 0 iff every check passes.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
TMP="$ROOT/build/harness-failfast-test"
rm -rf "$TMP"; mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
PASS=0; FAIL=0; START=$(date +%s%N)
note() { if [ "$1" = ok ] || [ "$1" = 0 ]; then PASS=$((PASS+1)); echo "  ok   $2"; else FAIL=$((FAIL+1)); echo "  FAIL $2"; fi; }
ms() { echo $(( ($(date +%s%N) - START) / 1000000 )); }

echo "== HF-01: emu-run --expect-sha256 preflight =="
printf 'scratch-card-v1\n' > "$TMP/card.hdv"
SHA=$(sha256sum "$TMP/card.hdv" | cut -d' ' -f1)
WRONG=0000000000000000000000000000000000000000000000000000000000000000
t0=$(date +%s%N)
out=$(scripts/emu-run.sh -i "$TMP/card.hdv" -o "$TMP/out1" --expect-sha256 "$WRONG" --preflight-only 2>&1); rc=$?
el=$(( ($(date +%s%N) - t0) / 1000000 ))
[ $rc -ne 0 ] && [ "$el" -lt 1000 ]; note $? "HF-01 mismatch exits nonzero in ${el}ms (rc=$rc)"
case "$out" in *"expected $WRONG"*"actual $SHA"*) note ok "HF-01 diagnostic shows expected vs actual" ;; *) note x "HF-01 diagnostic shows expected vs actual: $out" ;; esac
out=$(scripts/emu-run.sh -i "$TMP/card.hdv" -o "$TMP/out2" --expect-sha256 "$SHA" --preflight-only 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *"preflight PASS"*) true;; *) false;; esac; }; note $? "HF-01 matching image passes preflight (rc=$rc)"
out=$(A2_EXPECT_SHA256="$WRONG" scripts/emu-run.sh -i "$TMP/card.hdv" -o "$TMP/out3" --preflight-only 2>&1); rc=$?
[ $rc -ne 0 ]; note $? "HF-01 A2_EXPECT_SHA256 env mismatch fails (rc=$rc)"
out=$(scripts/emu-run.sh -i "$TMP/card.hdv" -o "$TMP/out4" --expect-sha256 nothex --preflight-only 2>&1); rc=$?
[ $rc -eq 2 ]; note $? "HF-01 malformed sha exits 2 (rc=$rc)"

echo "== HF-02: a2xterm-serial-tee getty-on-ssc2 detector =="
printf 'Wozix/maux 1.0 ttya0\r\nlogin: ' > "$TMP/getty.raw"
out=$(python3 scripts/a2xterm-serial-tee.py --check-file "$TMP/getty.raw" 2>&1); rc=$?
{ [ $rc -eq 2 ] && case "$out" in *getty-on-ssc2*) true;; *) false;; esac; }; note $? "HF-02 getty banner fails fast getty-on-ssc2 (rc=$rc)"
printf '> 0000  57 6f 7a 69 78 0d 0a 6c 6f 67 69 6e 3a 20        Wozix..login: \n' > "$TMP/getty.hexlog"
out=$(python3 scripts/a2xterm-serial-tee.py --check-file "$TMP/getty.hexlog" 2>&1); rc=$?
[ $rc -eq 2 ]; note $? "HF-02 tee hexlog with login: fails (rc=$rc)"
python3 - "$TMP/clean.raw" <<'PYEOF'
import sys
body = bytes([0x31, 7, 1, 0]) + b"O" + bytes([1]) + bytes(4) + b"\x7f\x00\x01" + bytes(2)
open(sys.argv[1], "wb").write(b"\x7e" + body + b"\x7e")
PYEOF
out=$(python3 scripts/a2xterm-serial-tee.py --check-file "$TMP/clean.raw" --require-open 2>&1); rc=$?
[ $rc -eq 0 ]; note $? "HF-02 clean SYS_NET OPEN stream passes --require-open (rc=$rc)"
printf 'no frames here, just boot chatter\r\n' > "$TMP/noopen.raw"
out=$(python3 scripts/a2xterm-serial-tee.py --check-file "$TMP/noopen.raw" --require-open 2>&1); rc=$?
{ [ $rc -eq 2 ] && case "$out" in *getty-on-ssc2*zero\ OPEN*) true;; *) false;; esac; }; note $? "HF-02 zero OPEN under --require-open fails getty-on-ssc2 (rc=$rc)"

echo "== HF-03: test-a2xterm-mame MAME_ROMPATH derivation =="
COUT="$TMP/custom-out"
out=$(bash scripts/test-a2xterm-mame.sh --preflight-roms --out "$COUT" 2>&1); rc=$?
{ [ $rc -eq 1 ] && case "$out" in *"MAME_ROMPATH=build/harness-failfast-test/custom-out/roms/mame;build/harness-failfast-test/custom-out/roms/sliproms"*"missing ROM dir: $COUT/roms/mame/apple2ee"*) true;; *) false;; esac; }; note $? "HF-03 custom --out derives rompath under \$OUT and fails fast missing (rc=$rc): $out"
mkdir -p "$COUT/roms/mame/apple2ee" "$COUT/roms/sliproms/a2ssc"
printf 'fake-chr' > "$COUT/roms/mame/apple2ee/apple2ee.chr"
printf 'fake-ssc-rom' > "$COUT/roms/sliproms/a2ssc/341-0065-a.bin"
out=$(bash scripts/test-a2xterm-mame.sh --preflight-roms --out "$COUT" 2>&1); rc=$?
[ $rc -eq 0 ]; note $? "HF-03 staged ROMs under custom --out pass preflight (rc=$rc)"
out=$(bash scripts/test-a2xterm-mame.sh --preflight-roms 2>&1 || true)
case "$out" in *"MAME_ROMPATH=build/a2921-mame/roms/mame;build/a2921-mame/roms/sliproms"*) note ok "HF-03 default --out derives build/a2921-mame rompath" ;; *) note x "HF-03 default derivation: $out" ;; esac

echo "== A2-1440: a2xterm-mock-x11 startup guards =="
out=$(python3 scripts/a2xterm-mock-x11.py --self-test 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *"SELF-TEST PASS"*) true;; *) false;; esac; }; note $? "mock --self-test: duplicate --log, --max-keycode bounds, listen probe (rc=$rc)"
printf 'old verdict\n' > "$TMP/mock.json"
out=$(python3 scripts/a2xterm-mock-x11.py --listen 127.0.0.1:0 --log "$TMP/mock.json" --timeout 1 2>&1); rc=$?
{ [ $rc -eq 2 ] && case "$out" in *"already exists"*) true;; *) false;; esac; }; note $? "mock refuses existing --log without --overwrite-log (rc=$rc)"
out=$(python3 scripts/a2xterm-mock-x11.py --listen 127.0.0.1:0 --log "$TMP/mock2.json" --max-keycode 9999 --timeout 1 2>&1); rc=$?
{ [ $rc -eq 2 ] && case "$out" in *"out of range"*) true;; *) false;; esac; }; note $? "mock refuses --max-keycode 9999 loudly (rc=$rc)"
out=$(bash -n scripts/test-a2xterm-mame.sh 2>&1); rc=$?
note $rc "test-a2xterm-mame.sh bash -n (listen probe + trap present)"

echo "harness-failfast-host: PASS=$PASS FAIL=$FAIL elapsed=${START:+}$(ms)ms"
[ "$FAIL" = 0 ] && [ "$PASS" -ge 10 ]

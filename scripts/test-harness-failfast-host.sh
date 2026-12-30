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

echo "== A2-1526: mock X11 startup/signal guards =="
out=$(python3 -I -B scripts/a2xterm-mock-x11.py --self-test 2>&1); rc=$?
case "$out" in *"a2xterm-mock-x11: SELF-TEST PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "a2xterm-mock-x11 --self-test: log refusal, overwrite, SIGTERM verdict (rc=$rc)"

echo "== A2-1441: workstation required-caller presence check =="
# Extract check_required_callers verbatim from the builder (no image build).
sed -n '/^# --- required-caller check/,/^# --- end required-caller check/p' \
    scripts/build-direct-workstation-image.sh | sed '$d' > "$TMP/caller-check.sh"
grep -q "check_required_callers()" "$TMP/caller-check.sh"
note $? "builder exposes extractable check_required_callers"
run_caller_check() { ( . "$TMP/caller-check.sh"; check_required_callers "$1" "$2" ); }
mkdir -p "$TMP/tools-ok" "$TMP/tools-missing" "$TMP/bin-empty" "$TMP/bin-sha"
# A2-1528: single source -- derive the expected list from the builder itself
# (the extracted block above carries the same REQUIRED_CALLERS line), so a
# new caller cannot drift the fixture out of sync with the real check.
REQUIRED_CALLERS=$(sed -n 's/^REQUIRED_CALLERS="\(.*\)"$/\1/p' scripts/build-direct-workstation-image.sh)
[ -n "$REQUIRED_CALLERS" ]
note $? "builder REQUIRED_CALLERS is extractable ($REQUIRED_CALLERS)"
for t in $REQUIRED_CALLERS; do printf 'x' > "$TMP/tools-ok/$t"; done
# Drop two known names (rand/host when present, else the list's tail) and
# assert the diagnostic names exactly them.
missing_list="rand host"
case " $REQUIRED_CALLERS " in *" rand "*) ;; *) missing_list=$(echo $REQUIRED_CALLERS | awk '{print $(NF-1), $NF}') ;; esac
for t in $REQUIRED_CALLERS; do case " $missing_list " in *" $t "*) ;; *) printf 'x' > "$TMP/tools-missing/$t" ;; esac; done
out=$(run_caller_check "$TMP/tools-ok" "$TMP/bin-empty" 2>&1); rc=$?
note $rc "all required callers present passes (rc=$rc)"
out=$(run_caller_check "$TMP/tools-missing" "$TMP/bin-empty" 2>&1); rc=$?
{ [ $rc -eq 1 ] && case "$out" in *"$missing_list"*) true;; *) false;; esac; }
note $? "missing $missing_list fails naming them (rc=$rc): $out"
printf 'x' > "$TMP/bin-sha/sha256sum.bin"
out=$(run_caller_check "$TMP/tools-ok" "$TMP/bin-sha" 2>&1); rc=$?
{ [ $rc -eq 1 ] && case "$out" in *sha256sum*) true;; *) false;; esac; }
note $? "built sha256sum.bin without installed sha256sum fails (rc=$rc)"
printf 'x' > "$TMP/tools-ok/sha256sum"
out=$(run_caller_check "$TMP/tools-ok" "$TMP/bin-sha" 2>&1); rc=$?
note $rc "installed sha256sum satisfies the conditional check (rc=$rc)"
out=$(run_caller_check "" "$TMP/bin-empty" 2>&1); rc=$?
[ $rc -eq 2 ]; note $? "no tools dir is a usage error rc=2 (rc=$rc)"
out=$(bash -n scripts/build-direct-workstation-image.sh 2>&1); rc=$?
note $rc "build-direct-workstation-image.sh bash -n"

echo "== A2-1528: a2xterm mame getty/rompath preflight =="
sed -n '/^# --- getty\/rompath preflight helpers/,/^# --- end getty\/rompath preflight helpers/p' \
    scripts/test-a2xterm-mame.sh | sed '$d' > "$TMP/preflight.sh"
grep -q 'getty_collision_verdict()' "$TMP/preflight.sh"
note $? "test-a2xterm-mame.sh exposes extractable preflight helpers"
mkdir -p "$TMP/preflight-out/roms/mame/apple2ee" "$TMP/preflight-out/roms/sliproms/a2ssc"
printf 'x' > "$TMP/preflight-out/roms/mame/apple2ee/apple2e.rom"
printf 'x' > "$TMP/preflight-out/roms/sliproms/a2ssc/341-0065-a.bin"
want="$(realpath --relative-to="$ROOT" "$TMP/preflight-out")/roms/mame;$(realpath --relative-to="$ROOT" "$TMP/preflight-out")/roms/sliproms"
out=$( ( ROOT="$ROOT"; . "$TMP/preflight.sh"; derive_mame_rompath "$TMP/preflight-out" ) 2>&1 )
[ "$out" = "$want" ]
note $? "MAME_ROMPATH derives from --out (got: $out)"
out=$( ( ROOT="$ROOT"; . "$TMP/preflight.sh"; preflight_roms "$TMP/preflight-out" "rodir" ) 2>&1 ); rc=$?
note $rc "staged ROM dirs pass the preflight (rc=$rc)"
out=$( ( ROOT="$ROOT"; . "$TMP/preflight.sh"; preflight_roms "$TMP/preflight-empty" "rodir" ) 2>&1 ); rc=$?
{ [ $rc -ne 0 ] && case "$out" in *"missing ROM dir"*) true;; *) false;; esac; }
note $? "missing ROM dir fails with a diagnostic (rc=$rc): $out"
out=$( ( . "$TMP/preflight.sh"; getty_collision_verdict $'ENABLE_GETTY=AUTO\n' 0 ) 2>&1 ); rc=$?
{ [ $rc -eq 3 ] && case "$out" in *"SSC2"*) true;; *) false;; esac; }
note $? "ENABLE_GETTY=AUTO without --getty-off is a collision (rc=$rc)"
out=$( ( . "$TMP/preflight.sh"; getty_collision_verdict $'ENABLE_GETTY=AUTO\n' 1 ) 2>&1 ); rc=$?
note $rc "--getty-off clears the collision (rc=$rc)"
out=$( ( . "$TMP/preflight.sh"; getty_collision_verdict $'ENABLE_GETTY=NO\n' 0 ) 2>&1 ); rc=$?
note $rc "ENABLE_GETTY=NO passes without the flag (rc=$rc)"
out=$( ( . "$TMP/preflight.sh"; getty_collision_verdict $'ENABLE_GETTY=YES\n' 0 ) 2>&1 ); rc=$?
{ [ $rc -eq 3 ] && case "$out" in *"SSC2"*) true;; *) false;; esac; }
note $? "ENABLE_GETTY=YES is a collision too (rc=$rc)"

echo "== A2-1442: a2zp-advisor a2prof ranked-JSON bridge =="
out=$(python3 scripts/a2zp-advisor.py --self-test 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *"SELF-TEST PASS"*) true;; *) false;; esac; }; note $? "a2zp-advisor --self-test: a2prof dynamic attribution + legacy formats (rc=$rc)"
out=$(python3 scripts/test_a2zp_advisor.py 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *"OK"*) true;; *) false;; esac; }; note $? "test_a2zp_advisor.py unit suite incl. a2prof CLI bridge (rc=$rc)"

echo "== A2-1444: a2-boot-cycle-delta (CB-02) =="
out=$(python3 scripts/a2-boot-cycle-delta.py --self-test 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *"SELF-TEST PASS"*) true;; *) false;; esac; }; note $? "a2-boot-cycle-delta --self-test: STATE delta + anchor shift + refusals (rc=$rc)"
printf 'STATE cycles=5000\n' > "$TMP/boot-base.log"; printf 'STATE cycles=5300\n' > "$TMP/boot-cand.log"
out=$(python3 scripts/a2-boot-cycle-delta.py "$TMP/boot-base.log" "$TMP/boot-cand.log" --first-anchor 86200000 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *"+86200000 -> +86200300"*) true;; *) false;; esac; }; note $? "boot delta CLI shifts first anchor by +300 (rc=$rc)"
printf 'STATE cycles=oops\n' > "$TMP/boot-bad.log"
out=$(python3 scripts/a2-boot-cycle-delta.py "$TMP/boot-base.log" "$TMP/boot-bad.log" 2>&1); rc=$?
{ [ $rc -eq 2 ] && case "$out" in *"malformed"*) true;; *) false;; esac; }; note $? "boot delta refuses malformed STATE cycles= with rc=2 (rc=$rc)"

echo "== A2-1446: rock-doctor preflight + /tmp pruner (CB-03) =="
out=$(python3 scripts/rock-doctor.py --self-test 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *"SELF-TEST PASS"*) true;; *) false;; esac; }; note $? "rock-doctor --self-test: dry-run/prune/JSON/refusals (rc=$rc)"
mkdir -p "$TMP/rd-tmp/a2-ephyra-stale1"; printf 'x' > "$TMP/rd-tmp/a2-ephyra-stale1/payload"
touch -d '2 hours ago' "$TMP/rd-tmp/a2-ephyra-stale1"
out=$(CCACHE_DIR="$TMP/ccache" python3 scripts/rock-doctor.py --prune-tmp --dry-run --tmp-dir "$TMP/rd-tmp" --max-age-min 20 2>&1); rc=$?
{ [ $rc -eq 0 ] && [ -d "$TMP/rd-tmp/a2-ephyra-stale1" ] && case "$out" in *"would prune"*) true;; *) false;; esac; }
note $? "rock-doctor CLI --dry-run lists stale dir, removes nothing (rc=$rc)"
out=$(CCACHE_DIR="$TMP/ccache" python3 scripts/rock-doctor.py --check --tmp-dir "$TMP/rd-tmp" --repo "$ROOT" --json 2>&1); rc=$?
printf '%s' "$out" | python3 -c 'import json,sys; d=json.load(sys.stdin); m={c["name"]:c["status"] for c in d["checks"]}; sys.exit(0 if m.get("stale_tmp")=="warn" and "repo" in m else 1)'
note $? "rock-doctor --check --json flags stale_tmp warn (rc=$rc)"

echo "== A2-1447: a2-ctxpack-helper strict gates (CB-04) =="
if [ -f scripts/a2-ctxpack-helper.py ]; then
    out=$(python3 scripts/a2-ctxpack-helper.py --self-test 2>&1); rc=$?
    { [ $rc -eq 0 ] && case "$out" in *"SELF-TEST PASS"*) true;; *) false;; esac; }; note $? "a2-ctxpack-helper --self-test: strict/worklist/stamp (rc=$rc)"
    printf 'pack-a: OK\nwarn: pack-b stale built_at_sha\n' > "$TMP/ctx-warn.txt"
    out=$(python3 scripts/a2-ctxpack-helper.py --strict-check --input "$TMP/ctx-warn.txt" 2>/dev/null); rc=$?
    [ $rc -eq 1 ]; note $? "CLI --strict-check --input exits 1 on warn line (rc=$rc)"
    printf 'pack-a: OK\n' > "$TMP/ctx-clean.txt"
    out=$(python3 scripts/a2-ctxpack-helper.py --strict-check --input "$TMP/ctx-clean.txt" 2>/dev/null); rc=$?
    [ $rc -eq 0 ]; note $? "CLI --strict-check --input exits 0 when clean (rc=$rc)"
else
    echo "  skip ctxpack helper (scripts/a2-ctxpack-helper.py not shipped)"
fi

echo "== A2-1449: a2-fold-preflight overlap map =="
out=$(python3 scripts/a2-fold-preflight.py --self-test 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *"SELF-TEST PASS"*) true;; *) false;; esac; }; note $? "a2-fold-preflight --self-test: overlaps/JSON/refusals (rc=$rc)"

echo "== A2-1519: a2xterm qualification scorer (HOST) =="
out=$(scripts/test-a2xterm-scorer-host.sh --scorer-only 2>&1); rc=$?
case "$out" in *"a2xterm-scorer-host: PASS="*"FAIL=0"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "A2-1519 a2xterm scorer host self-test --scorer-only (rc=$rc)"

echo "== A2-1522: OFT ABI + buildvcs static guards (HOST) =="
out=$(python3 -I -B scripts/check-oft-abi.py --self-test 2>&1); rc=$?
case "$out" in *"check-oft-abi: self-test PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "check-oft-abi --self-test (rc=$rc)"
out=$(python3 -I -B scripts/check-oft-abi.py 2>&1); rc=$?
case "$out" in *"check-oft-abi: PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "check-oft-abi live OFT_* table (SKIP not PASS; rc=$rc)"
out=$(python3 -I -B scripts/check-go-buildvcs.py --self-test 2>&1); rc=$?
case "$out" in *"check-go-buildvcs: self-test PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "check-go-buildvcs --self-test (rc=$rc)"
out=$(python3 -I -B scripts/check-go-buildvcs.py 2>&1); rc=$?
case "$out" in *"check-go-buildvcs: PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "check-go-buildvcs live tree (rc=$rc)"

echo "== A2-1524: P_TMP/P_TMP2 live across a B1_CALL (HOST) =="
out=$(python3 -I -B scripts/check-ptmp-clobber.py --self-test 2>&1); rc=$?
case "$out" in *"check-ptmp-clobber: self-test PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "check-ptmp-clobber --self-test (rc=$rc)"
out=$(python3 -I -B scripts/check-ptmp-clobber.py 2>&1); rc=$?
case "$out" in *"check-ptmp-clobber: PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "check-ptmp-clobber live B1_CALL clobbers (SKIP not PASS; rc=$rc)"

echo "== A2-1592: workstation CLASSIC/TOOLS staging guards =="
# A2-1573 rewrote the CLASSIC literal (adding wpuctl) and silently dropped
# a2mux, so the card shipped without /bin/a2mux.  Assert the critical staged
# tools are still in the CLASSIC + TOOLS staging sets, and that CLASSIC is
# append-only so a future edit cannot replace the whole list.
CLASSIC_VAL=$(grep '^CLASSIC=' scripts/build-direct-workstation-image.sh | sed 's/^CLASSIC=//; s/"//g; s/#.*//' | tr '\n' ' ')
TOOLS_VAL=$(sed -n 's/^TOOLS="\(.*\)"$/\1/p' scripts/build-playground-card.sh)
[ -n "$CLASSIC_VAL" ] && [ -n "$TOOLS_VAL" ]; note $? "CLASSIC + TOOLS parse from the build scripts"
for t in a2mux wpuctl crtblank mshwrap inetd a2xterm; do
    case " $CLASSIC_VAL $TOOLS_VAL " in
        *" $t "*) note ok "$t is staged (CLASSIC/TOOLS)" ;;
        *) note x "$t is MISSING from CLASSIC/TOOLS staging" ;;
    esac
done
grep -q '^CLASSIC="\$CLASSIC ' scripts/build-direct-workstation-image.sh
note $? "CLASSIC is append-only (multi-line) so an edit cannot drop an entry"

echo "== A2-1530: workstation stage CLI + built-tree OFT guard (HOST) =="
out=$(bash -n scripts/test-direct-workstation.sh 2>&1); rc=$?
[ $rc -eq 0 ]; note $? "test-direct-workstation.sh bash -n (rc=$rc)"
out=$(scripts/test-direct-workstation.sh --list-stages 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *netraw*|*banks*) true;; *) false;; esac; }; note $? "test-direct-workstation.sh --list-stages names the stages (rc=$rc)"
out=$(scripts/test-direct-workstation.sh --stage no-such-stage 2>&1); rc=$?
[ $rc -eq 2 ]; note $? "test-direct-workstation.sh --stage unknown exits 2 (rc=$rc)"
out=$(python3 -I -B scripts/check-oft-tags.py --self-test 2>&1); rc=$?
case "$out" in *"check-oft-tags --self-test: PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "check-oft-tags --self-test fixtures (rc=$rc)"
out=$(python3 -I -B scripts/check-oft-tags.py 2>&1); rc=$?
case "$out" in *"check-oft-tags: PASS"*) got=1;; *) got=0;; esac
[ "$rc" = 0 ] && [ "$got" = 1 ]; note $? "check-oft-tags live built tree (SKIP not PASS; rc=$rc)"
echo "== A2-1580: direct-checker invocation hints =="
for c in check-direct-pty check-direct-ksock-abi; do
    out=$(python3 -I -B "scripts/$c.py" --help 2>&1); rc=$?
    if [ "$rc" = 0 ] && printf '%s' "$out" | grep -qF "usage: $c.py KERNEL LISTING TOOLCHAIN_BIN"; then
        note ok "$c --help prints usage (rc=$rc)"
    else
        note x "$c --help prints usage (rc=$rc)"
    fi
    out=$(python3 -I -B "scripts/$c.py" 2>&1); rc=$?
    if [ "$rc" = 2 ] && printf '%s' "$out" | grep -qF "usage: $c.py KERNEL LISTING TOOLCHAIN_BIN"; then
        note ok "$c no-arg exits 2 with usage (rc=$rc)"
    else
        note x "$c no-arg exits 2 with usage (rc=$rc)"
    fi
done
grep -q 'MAME_ROMPATH="$(rel "$OUT")/roms/mame;$(rel "$OUT")/roms/sliproms"' scripts/test-a2942-mame.sh \
    && ! grep -q 'MAME_ROMPATH="build/a2942-mame' scripts/test-a2942-mame.sh
note $? "test-a2942-mame.sh derives MAME_ROMPATH from --out (HF-03)"

echo "== A2-1582: CARD_SHA256 summary + romset resolver =="
. scripts/lib/card-summary.sh
printf 'card-bytes\n' > "$TMP/card-summary.bin"
want="CARD_SHA256=$(sha256sum "$TMP/card-summary.bin" | cut -d' ' -f1) SIZE=$(stat -c %s "$TMP/card-summary.bin") PATH=$TMP/card-summary.bin"
out=$(card_summary_line "$TMP/card-summary.bin" 2>&1); rc=$?
{ [ "$rc" = 0 ] && [ "$out" = "$want" ]; }; note $? "card_summary_line exact format"
out=$(card_summary_line "$TMP/no-such-card" 2>&1); rc=$?
{ [ "$rc" = 1 ] && case "$out" in *"no image file"*) true;; *) false;; esac; }; note $? "card_summary_line fails on a missing file (rc=$rc)"
mkdir -p "$TMP/a2-1582-roms/apple2ee" "$TMP/a2-1582-roms/votrsc01a"
: > "$TMP/a2-1582-roms/apple2ee/342-0303-a.e8"
: > "$TMP/a2-1582-roms/apple2ee/342-0304-a.e10"
. scripts/lib/emu-roms.sh
out=$(A2_MAME_ROMS="$TMP/a2-1582-roms" a2_mame_roms_dir "$ROOT" 2>&1); rc=$?
{ [ "$rc" = 0 ] && [ "$out" = "$TMP/a2-1582-roms" ]; }; note $? "roms resolver honors A2_MAME_ROMS"
out=$(A2_MAME_ROMS= A2_MAME_ROMS_FALLBACK="$TMP/a2-1582-empty" a2_mame_roms_require "$TMP/a2-1582-empty" smoke 2>&1); rc=$?
{ [ "$rc" = 1 ] && case "$out" in *A2_MAME_ROMS*stage*) true;; *) false;; esac; }; note $? "roms require names the fix (rc=$rc)"
out=$(MAME_ROMPATH="$TMP/a2-1582-empty" scripts/emu-run.sh -i "$TMP/card.hdv" -o "$TMP/rom-preflight" --preflight-only 2>&1); rc=$?
{ [ "$rc" = 2 ] && case "$out" in *"no usable apple2ee romset"*) true;; *) false;; esac; }; note $? "emu-run rom preflight fails fast (rc=$rc)"
out=$(MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$TMP/a2-1582-roms")" scripts/emu-run.sh -i "$TMP/card.hdv" -o "$TMP/rom-preflight2" --preflight-only 2>&1); rc=$?
[ "$rc" = 0 ]; note $? "emu-run rom preflight accepts a usable set (rc=$rc)"
for f in scripts/build-direct-minix-image.sh scripts/build-direct-workstation-image.sh scripts/test-drive4-boot1-mame.sh; do
    grep -q 'card_summary_line' "$f"
    note $? "$f emits the CARD_SHA256 summary"
done
if [ -f scripts/seed-worktree.sh ]; then
    grep -q 'a2_mame_roms_require' scripts/test-drive4-boot1-mame.sh && \
        grep -q 'a2_mame_roms_require' scripts/test-a21556-boot1-mame.sh && \
        grep -q 'a2_mame_roms_dir' scripts/seed-worktree.sh
    note $? "drive4/a21556/seed use the shared romset resolver"
else
    echo "  skip seed resolver check (scripts/seed-worktree.sh not shipped)"
fi

echo "== A2-1584: a29xx resolver adoption + CB-09 guards =="
for f in scripts/test-a2937-mame.sh scripts/test-a2939-mame.sh scripts/test-a2940-mame.sh scripts/test-a2940-xterm-mame.sh scripts/test-a2941-mame.sh scripts/test-a2942-mame.sh scripts/test-a2945-mame.sh scripts/test-a2947-mame.sh scripts/test-a2xterm-mame.sh; do
    grep -q 'a2_mame_roms_require' "$f" && ! grep -q 'for c in "$ROOT/roms/mame"' "$f"
    note $? "$f uses the shared romset resolver"
done
if [ -f scripts/seed-worktree.sh ]; then
    grep -q 'mkdir -p "$T/build/tmp"' scripts/seed-worktree.sh
    note $? "seed-worktree.sh creates build/tmp"
else
    echo "  skip seed-worktree temp dir check (scripts/seed-worktree.sh not shipped)"
fi
mkdir -p "$TMP/a2-1584-ro-cache" && chmod 500 "$TMP/a2-1584-ro-cache"
out=$( ( . scripts/lib/stage-preflight.sh; CCACHE_DISABLE=; CCACHE_DIR="$TMP/a2-1584-ro-cache" stage_preflight_ccache_guard; printf '|%s' "${CCACHE_DISABLE:-}" ) 2>&1 ); rc=$?
{ [ "$rc" = 0 ] && case "$out" in *"not writable"*"|1") true;; *) false;; esac; }; note $? "ccache guard disables a read-only dir (got: $out)"
mkdir -p "$TMP/a2-1584-rw-cache"
out=$( ( . scripts/lib/stage-preflight.sh; CCACHE_DISABLE=; CCACHE_DIR="$TMP/a2-1584-rw-cache" stage_preflight_ccache_guard; printf '|%s' "${CCACHE_DISABLE:-}" ) 2>&1 ); rc=$?
{ [ "$rc" = 0 ] && [ "$out" = "|" ]; }; note $? "ccache guard leaves a writable dir alone"
( . scripts/lib/stage-preflight.sh; stage_preflight_env "$ROOT" >/dev/null 2>&1 )
[ -d "$ROOT/build/tmp" ]; note $? "stage_preflight_env ensures build/tmp"
chmod 700 "$TMP/a2-1584-ro-cache"

echo "== A2-2969: --until prefix vs multi-field output sentinel guard =="
# A2-2963: --until PTYCONTRACT matched the first fields of the later
# `^PTYCONTRACT (\d+)/(\d+) (PASS|FAIL) END$` line, so the stop marker
# fired early.  A trailing sentinel (" END", "ZZDONE") is required when
# the marker prefixes a multi-field regex parsed later in the same script.
if out=$(python3 -I -B - "$ROOT" <<'PYEOF'
import ast
import glob
import os
import re
import sys

PARSE_FUNCS = {"match", "search", "fullmatch", "compile", "finditer",
               "findall", "sub", "subn", "split"}


def resolve_strings(node, consts):
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return {node.value}
    if isinstance(node, ast.Name):
        return set(consts.get(node.id, ()))
    return set()


def leading_literal(pattern):
    p = pattern
    changed = True
    while changed:
        changed = False
        m = re.match(r"\(\?[aiLmsux]+\)", p)
        if m:
            p = p[m.end():]
            changed = True
            continue
        if p.startswith("(?:"):
            p = p[3:]
            changed = True
            continue
        if p.startswith("^"):
            p = p[1:]
            changed = True
            continue
        if p.startswith(r"\A"):
            p = p[2:]
            changed = True
            continue
    out = []
    i = 0
    while i < len(p):
        ch = p[i]
        if ch == "\\":
            if i + 1 < len(p) and p[i + 1] in r".^$*+?()[]{}|\\":
                out.append(p[i + 1])
                i += 2
                continue
            break
        if ch in ".^$*+?{}[]|()":
            break
        out.append(ch)
        i += 1
    return "".join(out)


def field_count(pattern):
    n = 0
    i = 0
    while i < len(pattern):
        ch = pattern[i]
        if ch == "\\":
            if i + 1 < len(pattern):
                if pattern[i + 1] in "dDwWsS":
                    n += 1
                i += 2
                continue
            break
        if ch == "[":
            j = i + 1
            if j < len(pattern) and pattern[j] == "^":
                j += 1
            if j < len(pattern) and pattern[j] == "]":
                j += 1
            while j < len(pattern) and pattern[j] != "]":
                if pattern[j] == "\\":
                    j += 2
                else:
                    j += 1
            n += 1
            i = j + 1 if j < len(pattern) else len(pattern)
            continue
        if ch == "(":
            n += 1
        i += 1
    return n


def scan(source, label):
    try:
        tree = ast.parse(source, filename=label)
    except SyntaxError as e:
        return ["%s: cannot parse: %s" % (label, e)]
    consts = {}
    for node in ast.walk(tree):
        if (isinstance(node, ast.Assign) and len(node.targets) == 1
                and isinstance(node.targets[0], ast.Name)
                and isinstance(node.value, ast.Constant)
                and isinstance(node.value.value, str)):
            consts.setdefault(node.targets[0].id, set()).add(node.value.value)
    marker_nodes = []
    sequences = []
    for node in ast.walk(tree):
        if isinstance(node, (ast.List, ast.Tuple, ast.Set)):
            sequences.append(node.elts)
        elif isinstance(node, ast.Call):
            sequences.append(node.args)
            for kw in node.keywords:
                if kw.arg == "--until":
                    for val in resolve_strings(kw.value, consts):
                        marker_nodes.append((kw.value.lineno, val))
    for elts in sequences:
        for i, elt in enumerate(elts[:-1]):
            if isinstance(elt, ast.Constant) and elt.value == "--until":
                val = elts[i + 1]
                for text in resolve_strings(val, consts):
                    marker_nodes.append((getattr(val, "lineno", elt.lineno), text))
            elif isinstance(elt, ast.Constant) and isinstance(elt.value, str) \
                    and elt.value.startswith("--until="):
                marker_nodes.append((elt.lineno, elt.value.split("=", 1)[1]))
    regexes = []
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        f = node.func
        if not (isinstance(f, ast.Attribute) and isinstance(f.value, ast.Name)
                and f.value.id == "re" and f.attr in PARSE_FUNCS):
            continue
        pat_nodes = []
        if node.args:
            pat_nodes.append(node.args[0])
        for kw in node.keywords:
            if kw.arg == "pattern":
                pat_nodes.append(kw.value)
        for pat_node in pat_nodes:
            for pattern in resolve_strings(pat_node, consts):
                if field_count(pattern) >= 2:
                    regexes.append((node.lineno, pattern,
                                    leading_literal(pattern)))
    problems = []
    for mline, marker in marker_nodes:
        if not marker or marker.strip() in {"END", "ZZDONE"}:
            continue
        for rline, pattern, lead in regexes:
            if rline > mline and lead and lead.startswith(marker):
                problems.append(
                    "%s:%d --until %r prefixes multi-field regex %r "
                    "parsed later at line %d" % (label, mline, marker,
                                                 pattern, rline))
    return problems


self_bad = '''
import re
cmd = ["sim", "--until", "PTYCONTRACT"]
out = "PTYCONTRACT 8/8 PASS END"
m = re.match(r"^PTYCONTRACT (\\d+)/(\\d+) (PASS|FAIL) END$", out)
'''
self_bad_var = '''
import re
MARKER = "PTYCONTRACT"
cmd = ["sim", "--until", MARKER]
m = re.match(r"^PTYCONTRACT (\\d+)/(\\d+) (PASS|FAIL) END$", out)
'''
self_good = '''
import re
cmd = ["sim", "--until", " END"]
m = re.match(r"^PTYCONTRACT (\\d+)/(\\d+) (PASS|FAIL) END$", out)
'''
self_zz = '''
import re
cmd = ["sim", "--until", "ZZDONE"]
m = re.match(r"^STEP (\\d+)/(\\d+) DONE ZZDONE$", out)
'''
for name, src, want in (("prefix literal", self_bad, True),
                        ("prefix variable", self_bad_var, True),
                        ("trailing END", self_good, False),
                        ("ZZDONE sentinel", self_zz, False)):
    got = bool(scan(src, name))
    if got != want:
        print("self-test failed for %s: got=%s want=%s" % (name, got, want))
        sys.exit(1)

root = sys.argv[1]
files = sorted(glob.glob(os.path.join(root, "scripts", "check-*.py")))
if not files:
    print("no scripts/check-*.py files found")
    sys.exit(1)
violations = []
for path in files:
    with open(path, encoding="utf-8", errors="replace") as f:
        violations += scan(f.read(), os.path.relpath(path, root))
if violations:
    print("FAIL %d --until prefix collision(s): %s" %
          (len(violations), "; ".join(violations)))
    sys.exit(1)
print("self-test 4/4; scanned %d check scripts; 0 --until prefix collisions"
      % len(files))
PYEOF
); then
    note ok "A2-2969 --until guard: $out"
else
    rc=$?
    note x "A2-2969 --until guard failed (rc=$rc): $out"
fi

echo "harness-failfast-host: PASS=$PASS FAIL=$FAIL elapsed=${START:+}$(ms)ms"
[ "$FAIL" = 0 ] && [ "$PASS" -ge 10 ]

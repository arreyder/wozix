#!/usr/bin/env bash
# test-a2xterm-scorer-host.sh -- A2-1519 deterministic HOST regression test
# (0 Docker, 0 MAME boots) for the consolidated a2xterm qualification kit.
#
# Scorer cases (synthetic captures through check-a2921-captures.py):
#   * 80-block MAUX_LC=1 inventory line + AllocColor op 84 = 8 -> ok, 0 failed
#   * 80-block line + op 84 = 0                                -> FAIL
#   * 65-block flat line + op 84 = 0                           -> ok (flat)
#   * SGR-wrapped A2921-XTERM-RC=0 marker                      -> stripped match
#   * an inventory line with neither 65b nor 80b               -> note
#   * an out-of-range 70-block line                             -> note, 0 failed
# End-to-end (unless --scorer-only): test-a2xterm-mame.sh --check-only on a
# synthetic OUT (mkfs card + the LC/op-84 scorecard) -> rc 0; then op 84 = 0
# -> rc 1.  The full arm needs the host a2minix (built on demand) and
# fsck.minix; the scorer-only arm is the fast fail-fast subset.
#
# usage: test-a2xterm-scorer-host.sh [--scorer-only]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
SCORER="$ROOT/scripts/check-a2921-captures.py"
HARNESS="$ROOT/scripts/test-a2xterm-mame.sh"
TMP="$ROOT/build/a2xterm-scorer-host"
rm -rf "$TMP"; mkdir -p "$TMP"
SCORER_ONLY=0
[ "${1:-}" = "--scorer-only" ] && SCORER_ONLY=1
PASS=0; FAIL=0

note() { if [ "$1" = 0 ]; then PASS=$((PASS+1)); echo "  ok   $2"; else FAIL=$((FAIL+1)); echo "  FAIL $2"; fi; }
grep_case() {
    if grep -qF -- "$2" "$1"; then note 0 "$3"; else note 1 "$3 (missing: $2)"; fi
}
grep_absent() {
    if grep -qF -- "$2" "$1"; then note 1 "$3 (unexpected: $2)"; else note 0 "$3"; fi
}

mk_snaps() { # DIR BLOCKLINE [SGR]
    local dir=$1 block=$2 sgr=${3:-0}
    mkdir -p "$dir/snaps"
    {
        echo "[ OK ] Mounted / (minix v2, read-write)"
        echo "msh$ "
        echo "A2921-START"
        echo "usage: a2xterm [-d display] [-e command]"
        echo "A2921-HELP-RC=2"
        echo "$block"
        echo "A2921-XTERM"
        if [ "$sgr" = 1 ]; then
            printf '\033[01;31mA2921-XTERM-RC=0\033[0m\n'
        else
            echo "A2921-XTERM-RC=0"
        fi
        echo "A2921-DONE"
        echo "System halted -- it is safe to reset."
    } > "$dir/snaps/001.txt"
}
mk_mock() { # FILE OP84
    sed "s/@OP84@/$2/" > "$1" <<'EOF'
{"checks": {"setup_request": true, "keyboard_map": true,
            "create_window_size": true, "first_frame_full": true,
            "later_bursts_small": true, "ops_seen": true, "typed_all": true,
            "marker_seen": true, "first_frame_24_rows": true, "ok": true},
 "ops": {"create_window": 2, "map_window": 1, "op84": @OP84@},
 "missing_ops": [],
 "row_texts": ["msh$ echo A2921-X11-OK", "A2921-X11-OK"],
 "expect": "A2921-X11-OK",
 "rows_tail": [[0, "msh$ echo A2921-X11-OK"], [1, "A2921-X11-OK"]],
 "type0": "echo A2921-X11-OK", "type1": "exit",
 "key_events_sent": 23, "image_text8_total": 72,
 "bursts": [40, 2], "max_later_burst": 2}
EOF
}
mk_wire() { # DIR
    printf 'conn 1 tcp://127.0.0.1:6066\n' > "$1/netgw.log"
    printf '> 0000  41 42 43  ABC\n< 0000  44 45 46  DEF\n' > "$1/tee.log"
}
run_scorer() { # CASE
    python3 "$SCORER" "$1" "$1/mock.json" "$1/netgw.log" "$1/tee.log" > "$1/out.log" 2>&1
}

echo "== scorer: LC overlay, AllocColor op 84 = 8 =="
C="$TMP/case-lc-ok"; mk_snaps "$C" "BIN      80b -                /bin/a2xterm"; mk_mock "$C/mock.json" 8; mk_wire "$C"
run_scorer "$C"; rc=$?
grep_case "$C/out.log" "ok   /bin/a2xterm is 80 blocks on the card (MAUX_LC=1 8-color overlay, 40,575 B)" \
    "80-block MAUX_LC=1 inventory recognized"
grep_absent "$C/out.log" "no 65b block field" "the stale 65-block note is gone"
grep_case "$C/out.log" "ok   X11 AllocColor op 84 exchanges: 8 (8-color palette)" "AllocColor op 84 = 8 is ok"
grep_case "$C/out.log" "== A2-921 scorecard: 0 checks failed ==" "the clean synthetic LC case scores 0 failed"
[ "$rc" = 0 ]; note $? "scorer rc 0 on the clean synthetic LC case (rc=$rc)"

echo "== scorer: LC overlay, AllocColor op 84 = 0 =="
C="$TMP/case-lc-fail"; mk_snaps "$C" "BIN      80b -                /bin/a2xterm"; mk_mock "$C/mock.json" 0; mk_wire "$C"
run_scorer "$C"; rc=$?
grep_case "$C/out.log" "FAIL X11 AllocColor op 84 exchanges: 0 (want >= 8 for the 80-block MAUX_LC=1 build)" \
    "op 84 = 0 fails on the LC build"
[ "$rc" = 1 ]; note $? "scorer rc 1 on the op-84 failure (rc=$rc)"

echo "== scorer: flat 65-block build, op 84 = 0 =="
C="$TMP/case-flat"; mk_snaps "$C" "BIN      65b -                /bin/a2xterm"; mk_mock "$C/mock.json" 0; mk_wire "$C"
run_scorer "$C"; rc=$?
grep_case "$C/out.log" "ok   /bin/a2xterm is 65 blocks on the card (flat build, 33,139 B)" \
    "65-block flat inventory recognized"
grep_case "$C/out.log" "ok   no X11 AllocColor op 84 exchange: the 65-block flat build uses a fixed palette" \
    "op 84 absence is ok for the flat build"
[ "$rc" = 0 ]; note $? "scorer rc 0 on the clean synthetic flat case (rc=$rc)"

echo "== scorer: SGR-wrapped marker =="
C="$TMP/case-sgr"; mk_snaps "$C" "BIN      80b -                /bin/a2xterm" 1; mk_mock "$C/mock.json" 8; mk_wire "$C"
run_scorer "$C"; rc=$?
if grep -q $'\033' "$C/snaps/001.txt"; then
    note 0 "the SGR case input really carries ESC bytes"
else
    note 1 "the SGR case input really carries ESC bytes"
fi
grep_case "$C/out.log" "ok   all 7 markers in order (boot..halt)" "the SGR-wrapped marker matched after stripping"
grep_case "$C/out.log" "== A2-921 scorecard: 0 checks failed ==" "the SGR case still scores 0 failed"
[ "$rc" = 0 ]; note $? "scorer rc 0 on the SGR case (rc=$rc)"

echo "== scorer: unknown inventory line keeps the note =="
C="$TMP/case-none"; mk_snaps "$C" "BIN      ??b -                /bin/a2xterm"; mk_mock "$C/mock.json" 8; mk_wire "$C"
run_scorer "$C" || true
grep_case "$C/out.log" "note /bin/a2xterm ls line has neither the 65b flat nor the 80b LC block field" \
    "an unknown inventory line is a note, not a mismatch"

# A2-1592: a numeric block count outside {65,80} is still a note (a future
# build must not fail the scorecard for a size the scorer does not know).
echo "== scorer: out-of-range block count keeps the note (A2-1592) =="
C="$TMP/case-oor"; mk_snaps "$C" "BIN      70b -                /bin/a2xterm"; mk_mock "$C/mock.json" 8; mk_wire "$C"
run_scorer "$C" || true
grep_case "$C/out.log" "note /bin/a2xterm ls line has neither the 65b flat nor the 80b LC block field" \
    "an out-of-range 70-block inventory line is a note, not a mismatch"
grep_case "$C/out.log" "== A2-921 scorecard: 0 checks failed ==" \
    "the out-of-range line does not fail the scorecard"

if [ "$SCORER_ONLY" = 1 ]; then
    echo "test-a2xterm-scorer-host: PASS=$PASS FAIL=$FAIL (scorer-only)"
    [ "$FAIL" = 0 ]; exit $?
fi

echo "== --check-only: end-to-end on a synthetic OUT =="
if ! command -v fsck.minix >/dev/null 2>&1; then
    echo "  note fsck.minix is not on this host; the --check-only arm is skipped"
else
    OUT="$TMP/out"
    mkdir -p "$OUT/tools" "$OUT/run/snaps"
    AM="$ROOT/build/tools/a2minix"
    if [ ! -x "$AM" ]; then
        if command -v go >/dev/null 2>&1; then
            mkdir -p "$ROOT/build/gocache" "$ROOT/build/tmp"
            GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" \
                go build -o "$AM" ./cmd/a2minix >"$TMP/a2minix-build.log" 2>&1 ||
                { echo "  FAIL a2minix build ($(tail -1 "$TMP/a2minix-build.log"))"; FAIL=$((FAIL+1)); AM=""; }
        else
            echo "  note go is not on this host; the --check-only arm is skipped"; AM=""
        fi
    fi
    if [ -n "$AM" ]; then
        ln -sf "$AM" "$OUT/tools/a2minix"
        "$AM" mkfs -2 -n 30 -i 256 -z 4096 "$OUT/card-a2914-prestage.hdv" >/dev/null
        cp "$OUT/card-a2914-prestage.hdv" "$OUT/run/disk.hdv"
        cp "$TMP/case-lc-ok/snaps/001.txt" "$OUT/run/snaps/001.txt"
        cp "$TMP/case-lc-ok/mock.json" "$OUT/run/mock-x11.json"
        cp "$TMP/case-lc-ok/netgw.log" "$OUT/run/netgw.log"
        cp "$TMP/case-lc-ok/tee.log" "$OUT/run/tee.log"
        printf 'frames=1 markers=7 why=synthetic\n' > "$OUT/run/summary.txt"
        bash "$HARNESS" --check-only --out "$OUT" > "$TMP/check-only-ok.log" 2>&1; rc=$?
        grep_case "$TMP/check-only-ok.log" "ok   /bin/a2xterm is 80 blocks on the card (MAUX_LC=1 8-color overlay, 40,575 B)" \
            "--check-only recognizes the LC build"
        grep_case "$TMP/check-only-ok.log" "ok   X11 AllocColor op 84 exchanges: 8 (8-color palette)" \
            "--check-only verifies AllocColor op 84"
        grep_case "$TMP/check-only-ok.log" "== MAME runs: 0 (--check-only) ==" "--check-only reports 0 MAME runs"
        grep_case "$TMP/check-only-ok.log" "test-a2xterm-mame: PASS" "--check-only scores the synthetic LC OUT PASS"
        [ "$rc" = 0 ]; note $? "--check-only rc 0 on the synthetic LC OUT (rc=$rc)"
        mk_mock "$OUT/run/mock-x11.json" 0
        bash "$HARNESS" --check-only --out "$OUT" > "$TMP/check-only-fail.log" 2>&1; rc=$?
        grep_case "$TMP/check-only-fail.log" "FAIL X11 AllocColor op 84 exchanges: 0" \
            "--check-only fails when op 84 is missing"
        [ "$rc" = 1 ]; note $? "--check-only rc 1 on the op-84 failure (rc=$rc)"
    fi
fi

echo "test-a2xterm-scorer-host: PASS=$PASS FAIL=$FAIL"
[ "$FAIL" = 0 ]

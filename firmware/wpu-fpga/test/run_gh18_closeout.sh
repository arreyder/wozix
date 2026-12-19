#!/bin/sh
# run_gh18_closeout.sh -- A2-1903 GitHub #18 closeout chain.
#
# Runs the full #18 gate set TWICE and asserts the normalized gate
# outputs are byte-identical, then prints a canonical digest. Labels:
#
#   HOST     make test / make test-asan (C model, CLI, host parity)
#   RTL-sim  make rtl-check (7 testbenches, incl. the A2-1891/A2-1896
#            two-scenario replay and the injected-FAIL selftest)
#   HOST     make parity-gate (host == 65C02/a2emu65 == RTL TB, A + B)
#   SYNTH    make synth-gate (Yosys fit budget)
#   P&R      make par-gate (8 nextpnr seeds, min-Fmax margin)
#
# Deterministic: two runs print the same gate lines and digest. Run from
# firmware/wpu-fpga (the gh18-closeout make target does).
set -eu

[ -f Makefile ] && [ -d test ] || {
    echo "gh18-closeout: run from firmware/wpu-fpga" >&2
    exit 2
}

out=build/gh18-closeout
mkdir -p "$out"
fail=0

# Strip make's own chatter and recipe echoes so only gate output remains.
normalize() {
    # Drop recipe echoes and tool runtime noise (Verilator prints
    # walltime/CPU/alloced on every lint run; those lines are not gate
    # results and must not make the two runs differ).
    grep -vE '^(make\[|make: |cc |mkdir |install |    )' "$1" |
        grep -vE '^- Verilator:|^End of script\.|^Time spent:|^ *$'
}

run_gate() {
    name=$1; label=$2; shift 2
    rc1=0; rc2=0
    "$@" > "$out/$name-run1.raw" 2>&1 || rc1=$?
    "$@" > "$out/$name-run2.raw" 2>&1 || rc2=$?
    normalize "$out/$name-run1.raw" > "$out/$name-run1.log"
    normalize "$out/$name-run2.raw" > "$out/$name-run2.log"
    note=PASS
    if [ "$rc1" -ne 0 ] || [ "$rc2" -ne 0 ]; then
        # A2-1915: a gate's own make rc is authoritative; the marker
        # check below is an additional requirement, not a substitute.
        note="FAIL (rc $rc1/$rc2)"
        fail=1
    elif [ ! -s "$out/$name-run1.log" ]; then
        note="FAIL (empty output)"
        fail=1
    elif ! cmp -s "$out/$name-run1.log" "$out/$name-run2.log"; then
        note="FAIL (runs differ)"
        fail=1
    fi
    # A gate is only PASS if its own success line is present.
    case "$name" in
    test|test-asan)       marker="cli-e2e: PASS" ;;
    rtl-check)            marker="rtl-check: SDK" ;;
    parity-gate)          marker="a21891-parity: PASS" ;;
    synth-gate)           marker="synth-gate: PASS" ;;
    par-gate)             marker="par-gate: PASS" ;;
    *)                    marker="" ;;
    esac
    if [ "$note" = PASS ] && [ -n "$marker" ] && ! grep -qF "$marker" "$out/$name-run1.log"; then
        note="FAIL (missing $marker)"
        fail=1
    fi
    echo "gh18-closeout: $label $note"
}

# A2-1915: one-time prerequisites, built before the two-run assertion so
# a fresh checkout and a warm tree produce identical gate output: the
# maux SDK runtime (65C02 parity harness link) and the held-out trace.
( cd ../.. && make -s maux-sdk && python3 -I -B scripts/gen-a21891-parity.py --check ) \
    > "$out/prereq.log" 2>&1 || {
    echo "gh18-closeout: prerequisites FAIL (see $out/prereq.log)" >&2
    exit 1
}

echo "gh18-closeout: == run 1/2 and 2/2 (identical-output assertion) =="
run_gate test          "gate1 HOST   test       " make test
run_gate test-asan     "gate2 HOST   test-asan  " make test-asan
run_gate rtl-check     "gate3 RTL-sim rtl-check " make rtl-check
run_gate parity-gate   "gate4 HOST   parity     " make parity-gate
run_gate synth-gate    "gate5 SYNTH  synth-gate " make synth-gate
run_gate par-gate      "gate6 P&R    par-gate   " make par-gate

# --- injected-FAIL selftest (the gate that guards the gates) ----------
python3 -I -B test/check_rtl_log.py --selftest > "$out/selftest-checker.log" 2>&1 || fail=1
sh test/run_rtl_tb.sh --selftest > "$out/selftest-runner.log" 2>&1 || fail=1
printf 'ok\nFAIL injected\nb: FAIL (1)\n' > "$out/selftest-inject.log"
if python3 -I -B test/check_rtl_log.py "$out/selftest-inject.log" \
        --require 'b: PASS' > "$out/selftest-inject.out" 2>&1; then
    echo "gh18-closeout: gate7 HOST   injected-FAIL FAIL (accepted)"
    fail=1
else
    echo "gh18-closeout: gate7 HOST   injected-FAIL PASS (rejected)"
fi

# --- digest: parity A/B + seed stats + tb PASS count ------------------
par_a=$(sed -n 's/^A host : //p' "$out/parity-gate-run1.log" | tail -1)
par_b=$(sed -n 's/^B host : //p' "$out/parity-gate-run1.log" | tail -1)
seed_line=$(grep -a 'par-gate:' "$out/par-gate-run1.log" | tail -1 || true)
tb_pass=$(grep -ac 'tb_a2fpga_tap_mmio: PASS' "$out/rtl-check-run1.log" || true)
tb_fail=$(grep -ac 'FAIL' "$out/rtl-check-run1.log" || true)
echo "gh18-closeout: digest A=$par_a B=$par_b tb_pass=$tb_pass tb_fail=$tb_fail"
echo "gh18-closeout: digest seeds: $seed_line"
python3 - "$out" "$par_a" "$par_b" "$tb_pass" "$tb_fail" "$seed_line" <<'PY' > "$out/digest.log"
import hashlib, sys
out, a, b, tbp, tbf, seeds = sys.argv[1:7]
h = hashlib.sha256()
for part in (a, b, tbp, tbf, seeds):
    h.update(part.encode()); h.update(b"\0")
print("gh18-closeout-digest: sha256=%s" % h.hexdigest())
print("  parity_A=%s" % a)
print("  parity_B=%s" % b)
print("  tb_pass=%s tb_fail=%s" % (tbp, tbf))
print("  %s" % seeds)
PY
cat "$out/digest.log"

if [ "$fail" -ne 0 ]; then
    echo "gh18-closeout: FAIL"
    exit 1
fi
echo "gh18-closeout: PASS (all gates, two runs byte-identical)"

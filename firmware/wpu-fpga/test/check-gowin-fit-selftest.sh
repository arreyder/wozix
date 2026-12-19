#!/bin/sh
# check-gowin-fit-selftest.sh -- A2-1883 committed fixture for the
# synth-gowin budget gate (test/check-gowin-fit.py).
#
# Synthetic yosys stat logs prove all four behaviours without a yosys
# run:
#   1. a within-budget stat  -> PASS (rc 0)
#   2. the same stat twice   -> PASS (rc 0; duplicate blocks must never
#      be summed -- the A2-1881 double-count bug)
#   3. an over-budget stat   -> FAIL (rc 1, both caps named)
#   4. a log without a stat  -> SKIP (rc 0)
#   5. last block wins       -> rc follows the FINAL block, both ways
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
CHECK="$HERE/check-gowin-fit.py"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

pass_block() {
    cat <<'EOF'
=== a2fpga_proactive ===
   Number of cells:               4895
     LUT1                          799
     LUT2                          202
     LUT3                          298
     LUT4                         1169
     MUX2_LUT5                     580
     MUX2_LUT6                     220
     DFFC                          393
     DFFCE                         496
     DFFP                           32
     DFFPE                          32
     BSRAM                           0
EOF
}

fail_block() {
    cat <<'EOF'
=== a2fpga_proactive ===
   Number of cells:               9823
     LUT1                         1100
     LUT2                         1500
     LUT3                          300
     LUT4                         1193
     MUX2_LUT5                    1200
     DFFC                         1200
     DFFCE                        3900
     DFFP                           32
     DFFPE                          32
     BSRAM                           0
EOF
}

expect() { # want_rc want_str label
    set +e
    out=$(python3 "$CHECK" "$1" 2>&1)
    rc=$?
    set -e
    if [ "$rc" -ne "$2" ]; then
        echo "gowin-fit-selftest: FAIL $3 (rc=$rc want=$2)" >&2
        echo "$out" >&2
        exit 1
    fi
    case "$out" in
        *"$4"*) ;;
        *) echo "gowin-fit-selftest: FAIL $3 (missing '$4')" >&2
           echo "$out" >&2
           exit 1 ;;
    esac
    printf '  ok  %s (rc=%s, %s)\n' "$3" "$rc" "$4"
}

# 1. within budget
pass_block > "$TMP/pass.log"
expect "$TMP/pass.log" 0 "within budget" "PASS"

# 2. duplicate block: summing would give LUT 4936 / DFF 1906 and FAIL
pass_block > "$TMP/dup.log"
pass_block >> "$TMP/dup.log"
expect "$TMP/dup.log" 0 "duplicate stat blocks not summed" "PASS"

# 3. over budget: LUT 4093 > 3044 and DFF 5570 > 1728
fail_block > "$TMP/fail.log"
expect "$TMP/fail.log" 1 "over budget fires" "FAIL"

# 4. no stat section
: > "$TMP/empty.log"
expect "$TMP/empty.log" 0 "no stat -> SKIP" "SKIP"

# 5. the LAST block decides, in both directions
pass_block > "$TMP/last_fail.log"
fail_block >> "$TMP/last_fail.log"
expect "$TMP/last_fail.log" 1 "last block oversized" "FAIL"
fail_block > "$TMP/last_pass.log"
pass_block >> "$TMP/last_pass.log"
expect "$TMP/last_pass.log" 0 "last block within budget" "PASS"

echo "gowin-fit-selftest: PASS (6 checks)"

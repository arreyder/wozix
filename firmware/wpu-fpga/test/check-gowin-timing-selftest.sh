#!/bin/sh
# check-gowin-timing-selftest.sh -- A2-1885 committed fixture for the
# min-Fmax gate (test/check-gowin-timing.py).
#
# Synthetic timing reports prove:
#   1. Fmax above the budget          -> PASS (rc 0)
#   2. Fmax below the budget          -> FAIL (rc 1)
#   3. several clocks, one slow       -> FAIL (the slowest decides)
#   4. a report without an Fmax line  -> SKIP (rc 0; tool absent)
#   5. --skip REASON                  -> SKIP (rc 0)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
CHECK="$HERE/check-gowin-timing.py"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

expect() { # file want_rc want_str label
    set +e
    out=$(python3 "$CHECK" "$1" 2>&1)
    rc=$?
    set -e
    if [ "$rc" -ne "$2" ]; then
        echo "gowin-timing-selftest: FAIL $3 (rc=$rc want=$2)" >&2
        echo "$out" >&2
        exit 1
    fi
    case "$out" in
        *"$4"*) ;;
        *) echo "gowin-timing-selftest: FAIL $3 (missing '$4')" >&2
           echo "$out" >&2
           exit 1 ;;
    esac
    printf '  ok  %s (rc=%s, %s)\n' "$3" "$rc" "$4"
}

printf "Info: Max frequency for clock 'clk': 71.43 MHz (PASS at 54.00 MHz)\n" \
    > "$TMP/pass.log"
expect "$TMP/pass.log" 0 "above budget" "PASS"

printf "Info: Max frequency for clock 'clk': 42.10 MHz (FAIL at 54.00 MHz)\n" \
    > "$TMP/fail.log"
expect "$TMP/fail.log" 1 "below budget fires" "FAIL"

cat > "$TMP/multi.log" <<'EOF'
Info: Max frequency for clock 'clk_pixel': 88.00 MHz
Info: Max frequency for clock 'clk_logic': 47.50 MHz
Info: Max frequency for clock 'clk_hdmi': 140.00 MHz
EOF
expect "$TMP/multi.log" 1 "slowest clock decides" "FAIL"

printf "nextpnr-himbaechel: no timing summary here\n" > "$TMP/empty.log"
expect "$TMP/empty.log" 0 "no Fmax -> SKIP" "SKIP"

set +e
out=$(python3 "$CHECK" --skip "nextpnr-himbaechel not installed" 2>&1)
rc=$?
set -e
if [ "$rc" -ne 0 ] || ! printf '%s' "$out" | grep -q "SKIP"; then
    echo "gowin-timing-selftest: FAIL explicit skip (rc=$rc)" >&2
    exit 1
fi
printf '  ok  explicit skip (rc=%s, SKIP)\n' "$rc"

echo "gowin-timing-selftest: PASS (5 checks)"

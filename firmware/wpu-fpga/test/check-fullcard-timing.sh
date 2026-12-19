#!/bin/sh
# check-fullcard-timing.sh -- GitHub #18 Gate 1 full-card timing boundary
# (A2-1913).
#
# The standalone LFSR probe P&R numbers (`make par-gate`, `make
# coproc-pnr`) are NON-DEPLOYABLE-PROBE estimates from probe tops with no
# card pin constraints.  They are NOT integrated a2fpga_core (a2n20v2)
# card timing: the real card top adds HDMI, the virtual Mockingboard and
# the clocking tree, and the vendor flow is Gowin EDA, which is absent on
# this host.
#
# This gate therefore emits `SKIP/BLOCKED` (never PASS) while the real
# card top or the Gowin EDA flow is unavailable.  Even if both were
# present the integrated run is not implemented here, so the status
# stays SKIP/BLOCKED: a PASS is only possible from a real integrated
# a2fpga_core P&R, which this repository does not contain.
#
# Usage: sh test/check-fullcard-timing.sh [--selftest]
# Exit:  0 always (SKIP/BLOCKED is not a failure), 1 selftest failure.
set -u

selftest() {
    out=$(sh "$0" 2>&1)
    rc=$?
    if [ "$rc" -ne 0 ]; then
        echo "check-fullcard-timing: selftest FAIL (nonzero exit $rc)"
        return 1
    fi
    if ! printf '%s\n' "$out" | grep -q 'SKIP/BLOCKED'; then
        echo "check-fullcard-timing: selftest FAIL (no SKIP/BLOCKED status)"
        return 1
    fi
    if printf '%s\n' "$out" | grep -q 'fullcard-timing: PASS'; then
        echo "check-fullcard-timing: selftest FAIL (emitted a PASS status)"
        return 1
    fi
    echo "check-fullcard-timing: selftest PASS (always SKIP/BLOCKED, never PASS)"
    return 0
}

case "${1:-}" in
--selftest)
    selftest
    exit $? ;;
--help|-h)
    sed -n '2,20p' "$0"
    exit 0 ;;
esac

card_top=absent
for d in "${A2FPGA_CORE_DIR:-}" ../a2fpga ../a2fpga_core; do
    [ -n "$d" ] || continue
    if [ -f "$d/a2fpga_core.v" ] || [ -f "$d/rtl/a2fpga_core.v" ]; then
        card_top="$d"
        break
    fi
done

gowin=absent
if command -v gw_sh >/dev/null 2>&1; then
    gowin=$(command -v gw_sh)
fi

echo "fullcard-timing: SKIP/BLOCKED (a2fpga_core integrated card top: $card_top; Gowin EDA: $gowin)"
echo "fullcard-timing: the standalone LFSR probe P&R (NON-DEPLOYABLE-PROBE) is NOT full-card timing"
echo "fullcard-timing: a success status requires a real integrated a2fpga_core place-and-route (HDMI + virtual Mockingboard + clocks), which is not available here"
exit 0

#!/bin/sh
# check_gh18.sh — A2-1827 (GitHub #18) truth gate.
#
# Machine-checks the two hardware truths and the decoupling claim that
# the HOST tests cannot see by themselves:
#   1. the docs/header state the raw slot R/W polarity (HIGH = READ,
#      LOW = WRITE) and the normalized-event conversion;
#   2. slot pin 19 is documented as video composite sync, never as a
#      CPU opcode-fetch SYNC pin, and the physical/inferred/emu-oracle
#      matrix is present;
#   3. the fabric/BRAM numbers are marked unverified (no synthesis);
#   4. the passive trace headers include no active engine and the built
#      test binaries contain no bulkio engine symbols.
#
# Run from firmware/wpu-fpga (the Makefile does); exits non-zero on any
# missing claim or coupling regression.
set -u

cd "$(dirname "$0")/.." || exit 2

fail=0
bad() {
    echo "FAIL check_gh18: $1"
    fail=1
}
require() { # file pattern message
    if ! grep -q -F -- "$2" "$1"; then
        bad "$3 (missing '$2' in $1)"
    fi
}
forbid() { # file pattern message
    if grep -q -F -- "$2" "$1"; then
        bad "$3 (found '$2' in $1)"
    fi
}

DOC=../../docs/hardware/wpu/a2fpga-bus-trace-architecture.md
HDR=include/a2fpga_trace.h
RDC_DOC=../../docs/architecture/a2fpga-streaming-reducer-spec.md

# ---- 1. raw R/W polarity (IIe RM table 7-19a) ----------------------
require "$DOC" "HIGH = READ" "doc states raw R/W READ is HIGH"
require "$DOC" "LOW = WRITE" "doc states raw R/W WRITE is LOW"
require "$DOC" "table 7-19a" "doc cites the //e reference table"
require "$HDR" "A2F_RW_PIN_READ" "header names the raw READ level"
require "$HDR" "A2F_RW_PIN_WRITE" "header names the raw WRITE level"
require "$HDR" "a2f_rw_pin_to_flags" "header declares raw->normalized conversion"
require "$HDR" "a2f_flags_to_rw_pin" "header declares normalized->raw conversion"
require "$HDR" "A2F_EV_IS_READ" "header declares the normalized READ predicate"
require "$HDR" "A2F_EV_IS_WRITE" "header declares the normalized WRITE predicate"

# ---- 2. pin 19 truth + visibility matrix ---------------------------
require "$DOC" "pin 19" "doc names slot pin 19"
require "$DOC" "video composite SYNC" "doc says pin 19 is video composite sync"
require "$HDR" "video composite SYNC" "header says pin 19 is video composite sync"
require "$HDR" "A2F_VIS_PHYSICAL" "header declares the physical class"
require "$HDR" "A2F_VIS_INFERRED" "header declares the inferred class"
require "$HDR" "A2F_VIS_EMU_ORACLE" "header declares the emu-oracle class"
require "$DOC" "**physical**" "doc has the physical matrix rows"
require "$DOC" "**inferred**" "doc has the inferred matrix rows"
require "$DOC" "emu-oracle-only" "doc has the emu-oracle-only matrix rows"
forbid "$HDR" "SYNC asserted: this cycle is an opcode fetch" \
       "header must not claim SYNC is a sensed opcode fetch"
forbid "$DOC" "Opcode-fetch tag" \
       "doc must not list SYNC as a sensed opcode-fetch tag"

# ---- 3. unverified fabric/BRAM estimates ---------------------------
require "$HDR" "A2F_BUDGET_VERIFIED" "header marks the budget unverified"
require "$HDR" "UNVERIFIED" "header labels the budget estimates"
require "$DOC" "UNVERIFIED ESTIMATES" "doc labels the budget estimates"
require "$DOC" "synthesis baseline" "doc defers the numbers to synthesis"
require "$RDC_DOC" "Unverified estimates" "reducer spec labels its budget"
require "$DOC" "64 KiB BRAM" "doc still records the ring estimate"

# ---- 4. decoupling from the A2-1652 active engine ------------------
for f in include/a2fpga_trace.h include/a2fpga_capture.h \
         include/a2fpga_replay.h include/a2fpga_reducer.h; do
    if grep -q -E '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]a2fpga_bulkio\.h[>"]' "$f"; then
        bad "$f includes a2fpga_bulkio.h"
    fi
done
require "$DOC" "## 3.2 Engine decoupling" "doc states the decoupling contract"

if [ -f build/test_plain ]; then
    if nm -g build/test_plain 2>/dev/null | grep -q ' a2f_bulk'; then
        bad "passive trace test binary links bulkio symbols"
    fi
fi
if [ -f build/bench_reducer ]; then
    if nm -g build/bench_reducer 2>/dev/null | grep -q ' a2f_bulk'; then
        bad "reducer bench binary defines bulkio engine symbols"
    fi
fi
if [ -f build/test_reducer ]; then
    if nm -g build/test_reducer 2>/dev/null | grep -q ' a2f_bulk'; then
        bad "reducer test binary defines bulkio engine symbols"
    fi
    if nm -u build/test_reducer 2>/dev/null | grep -q ' a2f_bulk'; then
        bad "reducer test binary references bulkio engine symbols"
    fi
fi

# ---- 5. passive tap (A2-1862): passivity, oracle gating, ring cap --
TAP_HDR=include/a2fpga_passive_tap.h
AUDIT=../../docs/hardware/wpu/a2fpga-hardware-toolchain-audit.md
require "$TAP_HDR" "PASSIVE ONLY" "tap header states the passive invariant"
require "$TAP_HDR" "a2f_tap_set_oracle_sync" "tap header gates the HOST oracle path"
require "$TAP_HDR" "A2F_TAP_RING_RECORDS_MAX" "tap header exposes the BSRAM ring cap"
require "$TAP_HDR" "GW2AR-LV18QN88C8/I7" "tap header names the production part"
require "$AUDIT" "GW2AR-LV18QN88C8/I7" "audit names the production part"
require "$AUDIT" "1,728 records" "audit states the real BSRAM ring cap"
require "$DOC" "synthesis baseline" "doc defers the tap numbers to a synthesis baseline"
forbid "$TAP_HDR" "a2fpga_bulkio.h" "tap header must not include the active engine"
if [ -f build/test_passive_tap ]; then
    if nm -g build/test_passive_tap 2>/dev/null | grep -q ' a2f_bulk'; then
        bad "passive tap test binary links bulkio symbols"
    fi
fi
if [ -f build/test_passive_tap_asan ]; then
    if nm -g build/test_passive_tap_asan 2>/dev/null | grep -q ' a2f_bulk'; then
        bad "passive tap ASan binary links bulkio symbols"
    fi
fi

# ---- 6. A2-1863 (GitHub #19): the proactive engine is engine-free -----
PRO_HDR="include/a2fpga_proactive.h"
for h in include/a2fpga_bulkio.h include/a2fpga_reducer.h; do
    if grep -q -E "^[[:space:]]*#[[:space:]]*include[[:space:]]*[<\"]$h[>\"]" "$PRO_HDR"; then
        bad "$PRO_HDR includes $h"
    fi
done
if [ -f build/test_proactive ]; then
    if nm -g build/test_proactive 2>/dev/null | grep -q -E ' a2f_(bulk|reducer)'; then
        bad "proactive test binary links an active engine"
    fi
fi
if [ -f build/bench_proactive ]; then
    if nm -g build/bench_proactive 2>/dev/null | grep -q ' a2f_bulk'; then
        bad "proactive bench binary defines bulkio engine symbols"
    fi
fi

if [ "$fail" -ne 0 ]; then
    echo "check_gh18: FAIL"
    exit 1
fi
echo "check_gh18: PASS"
exit 0

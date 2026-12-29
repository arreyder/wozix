#!/bin/sh
# A2-4176/A2-4196/A2-4210 full-card a2n20v2 gw_sh synthesis/P&R/timing
# harness wrapper (Config 2 280x192 + RING_AW=10 default for MB4=1).
set -u
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FW=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
# Resolve the default upstream cache relative to the checkout root (plus
# its parent for worktree layouts), never assuming a fixed 4-level climb.
if [ -z "${A2FPGA_CORE_DIR:-}" ]; then
  for candidate in \
    "$FW/../../upstream-cache/a2fpga_core" \
    "$FW/../../../upstream-cache/a2fpga_core" \
    "$FW/../../../../upstream-cache/a2fpga_core"; do
    if [ -d "$candidate/boards/a2n20v2" ]; then
      A2FPGA_CORE_DIR=$candidate
      break
    fi
  done
  A2FPGA_CORE_DIR=${A2FPGA_CORE_DIR:-$FW/../../upstream-cache/a2fpga_core}
fi
export A2FPGA_WPU_FPGA_DIR="$FW"
export A2FPGA_CORE_DIR
export A2N20V2_GOWIN_WORK=${A2N20V2_GOWIN_WORK:-"$FW/build/a2n20v2-fullcard-cfg2"}

# A2-4196 parameter defaults/validation (Tcl validates independently too).
A2_MB4_PROFILE=${A2_MB4_PROFILE:-0}
if [ -z "${A2_RING_AW:-}" ]; then
  if [ "$A2_MB4_PROFILE" = "1" ]; then A2_RING_AW=10; else A2_RING_AW=9; fi
fi
A2_ENABLE_RASTER=${A2_ENABLE_RASTER:-1}
BUILD_DATETIME=${BUILD_DATETIME:-20261229000000}
export A2_MB4_PROFILE A2_RING_AW A2_ENABLE_RASTER BUILD_DATETIME

case "$A2_MB4_PROFILE" in 0|1) ;; *) echo "a2n20v2-fullcard-synth: FAIL (A2_MB4_PROFILE must be 0 or 1: $A2_MB4_PROFILE)" >&2; exit 2;; esac
case "$A2_RING_AW" in 9|10) ;; *) echo "a2n20v2-fullcard-synth: FAIL (A2_RING_AW must be 9 or 10: $A2_RING_AW)" >&2; exit 2;; esac
case "$A2_ENABLE_RASTER" in 0|1) ;; *) echo "a2n20v2-fullcard-synth: FAIL (A2_ENABLE_RASTER must be 0 or 1: $A2_ENABLE_RASTER)" >&2; exit 2;; esac
case "$BUILD_DATETIME" in
  [0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]) ;;
  *) echo "a2n20v2-fullcard-synth: FAIL (BUILD_DATETIME must be 14 digits: $BUILD_DATETIME)" >&2; exit 2;;
esac

if ! command -v gw_sh >/dev/null 2>&1; then
  echo "a2n20v2-fullcard-synth: SKIP (NON-DEPLOYABLE-PROBE harness; gw_sh absent; full-card synthesis/P&R/timing NOT RUN; prerequisite: Gowin EDA gw_sh with ghdl + yosys-slang plugins; never flash without separate owner approval)"
  exit 0
fi
if [ ! -d "$A2FPGA_CORE_DIR/boards/a2n20v2" ]; then
  echo "a2n20v2-fullcard-synth: FAIL (missing A2FPGA_CORE_DIR=$A2FPGA_CORE_DIR)" >&2
  exit 1
fi
gw_log="${TMPDIR:-/tmp}/a2n20v2-gw_sh.$$.log"
trap 'rm -f "$gw_log"' EXIT INT TERM
if (cd "$FW" && env -u DISPLAY gw_sh "$SCRIPT_DIR/run_a2n20v2_ring9_gowin.tcl") >"$gw_log" 2>&1; then
  gw_rc=0
else
  gw_rc=$?
fi
cat "$gw_log"
if [ "$gw_rc" -ne 0 ]; then
  echo "a2n20v2-fullcard-synth: FAIL (gw_sh full-card flow failed closed rc=$gw_rc)" >&2
  exit 1
fi
if grep -Eq '(^|[[:space:]])ERROR([[:space:]]|\()' "$gw_log"; then
  echo "a2n20v2-fullcard-synth: FAIL (gw_sh emitted ERROR lines; fail closed)" >&2
  exit 1
fi

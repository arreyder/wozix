#!/bin/sh
# A2-4176 full-card a2n20v2 gw_sh synthesis/P&R/timing harness wrapper.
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
export A2N20V2_GOWIN_WORK=${A2N20V2_GOWIN_WORK:-"$FW/build/a2n20v2-fullcard-ring9"}
if ! command -v gw_sh >/dev/null 2>&1; then
  echo "a2n20v2-fullcard-synth: SKIP (NON-DEPLOYABLE-PROBE harness; gw_sh absent; full-card synthesis/P&R/timing NOT RUN; prerequisite: Gowin EDA gw_sh with ghdl + yosys-slang plugins; never flash without separate owner approval)"
  exit 0
fi
if [ ! -d "$A2FPGA_CORE_DIR/boards/a2n20v2" ]; then
  echo "a2n20v2-fullcard-synth: FAIL (missing A2FPGA_CORE_DIR=$A2FPGA_CORE_DIR)" >&2
  exit 1
fi
if ! (cd "$FW" && gw_sh "$SCRIPT_DIR/run_a2n20v2_ring9_gowin.tcl"); then
  echo "a2n20v2-fullcard-synth: FAIL (gw_sh full-card flow failed closed)" >&2
  exit 1
fi

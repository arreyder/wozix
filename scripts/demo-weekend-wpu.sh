#!/usr/bin/env bash
# A2-1905 Weekend Demonstration Showcase -- one command.
#
#   scripts/demo-weekend-wpu.sh [--check] [--json] [--device /dev/ttyACM0]
#                               [--skip-build] [--work DIR]
#
# Runs the full end-to-end WPU demo: native/reactive/predictive comparison
# (MODEL), HOST predictor gates, a2emu65 65C02 measurements (native vs
# offload + module-exec smoke), the live module swap over the PTY USB-CDC
# loopback (plain + ASan/UBSan) and the .uf2 OFF/ON + a2stack CROSS-BUILD
# leg.  Nothing is flashed, no MAME, no os/ bytes.  Under --check the full
# table plus canonical JSON is printed and two runs are byte-identical.
#
# The driver is scripts/demo-weekend-wpu.py; see
# docs/architecture/weekend-demo-guide.md for the walkthrough.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
exec python3 "$ROOT/scripts/demo-weekend-wpu.py" "$@"

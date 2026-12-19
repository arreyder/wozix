#!/bin/sh
# run_proactive_sdk_emu.sh RUNNER IMAGE
#
# A2-1868: executes the 65C02 SDK guest image in the vrEmu6502 //e-lite
# harness twice -- once with the model card behind the bus (hardware
# path, snoop engine active) and once with an open-bus card (fail-closed
# software fallback).  The a2emu65 leg is documented as skipped: it has
# no card model and its $C0xx reads are not the //e's open bus, so a
# card probe there is meaningless.
set -eu
runner=$1
image=$2
trace=${3:-}
"$runner" "$image" card
"$runner" "$image" absent
if [ -n "$trace" ]; then
    # A2-1893: held-out trace parity through the real SDK objects.
    "$runner" "$trace" trace
fi
echo "proactive-sdk-emu: PASS (vrEmu6502: model card + fail-closed fallback${trace:+ + held-out trace parity})"
echo "proactive-sdk-emu: a2emu65 leg SKIPPED (no card model; open-bus semantics differ)"

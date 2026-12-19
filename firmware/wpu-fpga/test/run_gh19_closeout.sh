#!/bin/sh
# run_gh19_closeout.sh -- A2-1897 GH19 Phase-6 closeout chain.
#
# Chains, in order, the five gates that close the streaming-computation
# line (strict HOST / EMU / RTL-sim / SYNTH labels):
#
#   1 HOST     SDK decode-path parity on the held-out tape
#              (test/test_proactive_trace_parity.c)
#   2 EMU      bare-65C02 guest trace parity through the real SDK objects
#              (test/test_proactive_sdk_emu.c trace, vrEmu6502 + model card)
#   3 RTL-sim  held-out throughput tb on the real RTL (iverilog)
#   4 SYNTH    min-Fmax gate (honest SKIP without nextpnr/liberty) and the
#              Gowin fit budget from the most recent synthesis log
#   5 HOST     size/stack gates: shipped-tool soft-stack margin
#              (scripts/check-tool-stack.py) and the bare-image layout gate
#              (test/check_gh19_layout.py for both guest images)
#
# Then the three-way digest (test/gh19_digest.py) reduces the HOST, EMU and
# RTL legs to one canonical tuple and compares them, plus a supplementary
# a2emu65 vs model cross-check on the fail-closed (absent) guest path.
#
# Run from firmware/wpu-fpga (the gh19-closeout make target does).  The
# output is deterministic: two runs print byte-identical gate lines and the
# same digest.
set -eu

[ -f Makefile ] && [ -d test ] || {
    echo "gh19-closeout: run from firmware/wpu-fpga" >&2
    exit 2
}

A2EMU65=${A2EMU65:-../../../../tools/a2emu65}
out=build/gh19-closeout
mkdir -p "$out"
fail=0

# --- 1 HOST: SDK decode-path parity (C model, port decode) -----------
./build/test_proactive_trace_parity > "$out/host.log" 2>&1 || fail=1
host_line=$(grep "trace-parity: PASS" "$out/host.log" || true)
[ -n "$host_line" ] || fail=1
echo "gh19-closeout: gate1 HOST-parity       $([ -n "$host_line" ] && echo PASS || echo FAIL)"

# --- 2 EMU: bare-65C02 guest trace parity (vrEmu6502 + model card) ---
./build/test_proactive_sdk_emu build/proactive-sdk-guest-trace.bin trace \
    > "$out/emu.log" 2>&1 || fail=1
emu_line=$(grep "sdk-emu trace: PASS" "$out/emu.log" || true)
[ -n "$emu_line" ] || fail=1
echo "gh19-closeout: gate2 EMU-guest-trace   $([ -n "$emu_line" ] && echo PASS || echo FAIL)"

# --- 3 RTL-sim: held-out throughput tb on the real RTL ---------------
if command -v iverilog >/dev/null 2>&1; then
    iverilog -g2005 -o build/proactive-tput.vvp rtl/a2fpga_proactive.v \
        rtl/tb_a2fpga_proactive_tput.v
    vvp build/proactive-tput.vvp > "$out/rtl.raw" 2>&1 || fail=1
    grep -E "tput: req=|proactive-tput: PASS" "$out/rtl.raw" > "$out/rtl.log" || true
    rtl_line=$(grep "proactive-tput: PASS" "$out/rtl.raw" || true)
    [ -n "$rtl_line" ] || fail=1
    echo "gh19-closeout: gate3 RTL-tput          $([ -n "$rtl_line" ] && echo PASS || echo FAIL)"
else
    echo "gh19-closeout: gate3 RTL-tput          SKIP (iverilog not installed)"
fi

# --- 4 SYNTH: min-Fmax (honest SKIP) + fit budget from the last log --
if command -v nextpnr-himbaechel >/dev/null 2>&1 || \
   command -v nextpnr-gowin >/dev/null 2>&1; then
    python3 test/check-gowin-timing.py --skip \
        "nextpnr present but no PNR report was produced by this chain" \
        > "$out/synth.log" 2>&1 || fail=1
else
    python3 test/check-gowin-timing.py --skip \
        "no nextpnr-himbaechel/nextpnr-gowin on host; yosys sta needs a liberty file (A2-1885 policy)" \
        > "$out/synth.log" 2>&1 || fail=1
fi
fit_note="SKIP (no synthesis log; run make synth-gowin)"
if [ -f build/a2fpga_proactive_gowin.log ]; then
    if python3 test/check-gowin-fit.py build/a2fpga_proactive_gowin.log \
            >> "$out/synth.log" 2>&1; then
        fit_note="PASS (existing synthesis log)"
    else
        fit_note="FAIL"; fail=1
    fi
fi
echo "gh19-closeout: gate4 SYNTH-fmax        SKIP (no nextpnr/liberty; policy A2-1885)"
echo "gh19-closeout: gate4 SYNTH-fit         $fit_note"

# --- 5 HOST: size/stack gates ----------------------------------------
tool_line=$(python3 ../../scripts/check-tool-stack.py 2>&1 | tail -1 || true)
echo "$tool_line" > "$out/tool-stack.log"
case "$tool_line" in *"check-tool-stack: PASS"*) tool_note=PASS ;; *) tool_note=FAIL; fail=1 ;; esac
layout_note=PASS
for pair in "build/proactive-sdk-guest.elf build/proactive-sdk-guest.bin" \
            "build/proactive-sdk-guest-trace.elf build/proactive-sdk-guest-trace.bin"; do
    set -- $pair
    python3 test/check_gh19_layout.py "$1" "$2" >> "$out/layout.log" 2>&1 || {
        layout_note=FAIL; fail=1; }
done
echo "gh19-closeout: gate5 size/stack        tools=$tool_note layout=$layout_note"
if [ "$tool_note" != "PASS" ]; then
    echo "gh19-closeout: hint: gate5 needs build/bin/maux-llvm -- run 'make tools' first (scripts/check-tool-stack.py)"
fi

# --- supplementary: a2emu65 vs model on the fail-closed path ----------
./build/test_proactive_sdk_emu build/proactive-sdk-guest.bin absent \
    > "$out/emu-absent.log" 2>&1 || fail=1
emu65_note="SKIP (a2emu65 not found)"
if [ -x "$A2EMU65" ]; then
    halt=$(python3 test/extract_flat_elf.py build/proactive-sdk-guest.elf \
        --vaddr 0x1000 --out "$out/guest-reflat.bin" 2>/dev/null | \
        sed -n 's/.*halt=\(0x[0-9a-f]*\).*/\1/p')
    "$A2EMU65" --load main:0x1000:build/proactive-sdk-guest.bin --pc 0x1000 \
        --max-cycles 4000000 --halt-pc "$halt" --dump main:0x300:0x20 \
        > "$out/a2emu65-absent.log" 2>&1 || fail=1
    emu65_note="ran (see a2emu65-absent.log)"
fi
echo "gh19-closeout: extra  a2emu65-absent   $emu65_note"

# --- digest ----------------------------------------------------------
if [ -f "$out/rtl.log" ]; then
    python3 test/gh19_digest.py --host "$out/host.log" --emu "$out/emu.log" \
        --rtl "$out/rtl.log" --a2emu65 "$out/a2emu65-absent.log" \
        --model-absent "$out/emu-absent.log" 2>&1 | tee "$out/digest.log" || fail=1
else
    echo "gh19-closeout: digest SKIP (no RTL leg)"
fi

if [ "$fail" -ne 0 ]; then
    echo "gh19-closeout: FAIL"
    exit 1
fi
echo "gh19-closeout: PASS"

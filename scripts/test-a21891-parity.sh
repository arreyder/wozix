#!/bin/sh
# test-a21891-parity.sh — A2-1891/A2-1896 parity gate.
#
# Two held-out scenarios are replayed through the committed a2tapctl
# CLI + tap MMIO model three ways, and all three outputs must match:
#   A (capacity 64, A2-1891): arm all -> feed 22 records -> drain;
#   B (capacity 8, A2-1896):  the same 22 records overflow (14
#      evictions) -> status -> drain -> clear-ovf -> status -> four
#      bad commands.
#   1. HOST   : the CLI core against the C register model;
#   2. 65C02  : the same code compiled with mos-maux-clang and run under
#               a2emu65 (dumps read from $6000/$7000);
#   3. RTL-sim: rtl/tb_a2fpga_tap_mmio.v replaying the same vectors
#               (A at RING_AW=6, B at RING_AW=3).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=build/a21891
mkdir -p "$OUT"
A2EMU65=${A2EMU65:-$(command -v a2emu65 || echo ~/wozix/tools/a2emu65)}
INC="-I firmware/wpu-fpga/include"
SRC="firmware/wpu-fpga/guest/a2tapctl.c firmware/wpu-fpga/src/a2fpga_tap_mmio.c firmware/wpu-fpga/src/a2fpga_tap_guest.c firmware/wpu-fpga/src/a2fpga_passive_tap.c firmware/wpu-fpga/src/a2fpga_capture.c"
TB=firmware/wpu-fpga/rtl

echo "== 1. fixtures (held-out trace) =="
python3 -I -B scripts/gen-a21891-parity.py --check

echo "== 2. host CLI reference (A positive, B overflow/bad-command) =="
cc -std=c11 -O2 -Wall -Wextra -Werror $INC -o "$OUT/test_a21891_host" \
    firmware/wpu-fpga/test/test_a21891_host.c $SRC \
    firmware/wpu-fpga/src/a2fpga_replay.c
"$OUT/test_a21891_host" "$OUT/host-a.txt" "$OUT/host-b.txt"

echo "== 3. 65C02 harness under a2emu65 =="
sdk/maux/bin/mos-maux-clang -Oz $INC -I sdk/maux/include -o "$OUT/harness.bin" \
    firmware/wpu-fpga/test/a21891_guest_parity.c $SRC
"$A2EMU65" --load main:0x800:"$OUT/harness.bin" --pc 0x800 \
    --max-cycles 3000000 --dump main:0x6000:0x2000 > "$OUT/guest-dump.txt" 2>&1
python3 scripts/extract-a21891-dumps.py "$OUT/guest-dump.txt" \
    "$OUT/guest-a.txt" "$OUT/guest-b.txt"
cmp "$OUT/host-a.txt" "$OUT/guest-a.txt"
cmp "$OUT/host-b.txt" "$OUT/guest-b.txt"

echo "== 4. RTL testbench replay (A: AW6, B: AW3) =="
iverilog -g2001 -DE2E_RING_AW6 -o "$OUT/tb-a.vvp" \
    $TB/a2fpga_passive_tap.v $TB/a2fpga_tap_mmio.v $TB/tb_a2fpga_tap_mmio.v
sh firmware/wpu-fpga/test/run_rtl_tb.sh "$OUT/rtl-a.txt" \
    'tb_a2fpga_tap_mmio: PASS' -- vvp "$OUT/tb-a.vvp" \
    +VECTORS=firmware/wpu-fpga/test/a21891_vectors.txt
iverilog -g2001 -DE2E_RING_AW3 -o "$OUT/tb-b.vvp" \
    $TB/a2fpga_passive_tap.v $TB/a2fpga_tap_mmio.v $TB/tb_a2fpga_tap_mmio.v
sh firmware/wpu-fpga/test/run_rtl_tb.sh "$OUT/rtl-b.txt" \
    'tb_a2fpga_tap_mmio: PASS' -- vvp "$OUT/tb-b.vvp" \
    +VECTORS=firmware/wpu-fpga/test/a21891_overflow_vectors.txt

echo "== digests =="
echo "A host : $(sha256sum "$OUT/host-a.txt" | cut -d' ' -f1)"
echo "A guest: $(sha256sum "$OUT/guest-a.txt" | cut -d' ' -f1)"
echo "B host : $(sha256sum "$OUT/host-b.txt" | cut -d' ' -f1)"
echo "B guest: $(sha256sum "$OUT/guest-b.txt" | cut -d' ' -f1)"
echo "a21891-parity: PASS (host == 65C02/a2emu65 == RTL TB, A + B)"

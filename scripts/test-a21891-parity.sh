#!/bin/sh
# test-a21891-parity.sh — A2-1891 positive-path parity gate.
#
# The held-out a2trace_v1 trace (irq-rti scene, capacity 64, seed 7) is
# replayed through the committed a2tapctl CLI + tap MMIO model three
# ways, and all three drained outputs must be byte-identical:
#   1. HOST   : the CLI core against the C register model;
#   2. 65C02  : the same code compiled with mos-maux-clang and run under
#               a2emu65 (dump read from $4000);
#   3. RTL-sim: rtl/tb_a2fpga_tap_mmio.v replaying the same vectors.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=build/a21891
mkdir -p "$OUT"
A2EMU65=${A2EMU65:-$(command -v a2emu65 || echo ~/wozix/tools/a2emu65)}
INC="-I firmware/wpu-fpga/include"
SRC="firmware/wpu-fpga/guest/a2tapctl.c firmware/wpu-fpga/src/a2fpga_tap_mmio.c firmware/wpu-fpga/src/a2fpga_tap_guest.c firmware/wpu-fpga/src/a2fpga_passive_tap.c firmware/wpu-fpga/src/a2fpga_capture.c"

echo "== 1. fixtures (held-out trace) =="
python3 -I -B scripts/gen-a21891-parity.py --check

echo "== 2. host CLI reference =="
cc -std=c11 -O2 -Wall -Wextra -Werror $INC -o "$OUT/test_a21891_host" \
    firmware/wpu-fpga/test/test_a21891_host.c $SRC \
    firmware/wpu-fpga/src/a2fpga_replay.c
"$OUT/test_a21891_host" "$OUT/host-drain.txt"

echo "== 3. 65C02 harness under a2emu65 =="
sdk/maux/bin/mos-maux-clang -Oz $INC -I sdk/maux/include -o "$OUT/harness.bin" \
    firmware/wpu-fpga/test/a21891_guest_parity.c $SRC
"$A2EMU65" --load main:0x800:"$OUT/harness.bin" --pc 0x800 \
    --max-cycles 2000000 --dump main:0x4000:0x1000 > "$OUT/guest-dump.txt" 2>&1
python3 - "$OUT/guest-dump.txt" "$OUT/guest-drain.txt" <<'PY'
import sys
raw = open(sys.argv[1]).read()
line = [l for l in raw.splitlines() if l.startswith("main:$4000:")]
if not line:
    sys.exit("guest dump missing main:$4000:")
b = bytes(int(x, 16) for x in line[0].split(":", 2)[2].split())
n = b[0] | (b[1] << 8)
open(sys.argv[2], "wb").write(b[2:2 + n])
print("guest: bytes=%d" % n)
PY
cmp "$OUT/host-drain.txt" "$OUT/guest-drain.txt"

echo "== 4. RTL testbench replay =="
iverilog -g2001 -DE2E_RING_AW6 -o "$OUT/tb.vvp" \
    firmware/wpu-fpga/rtl/a2fpga_passive_tap.v \
    firmware/wpu-fpga/rtl/a2fpga_tap_mmio.v \
    firmware/wpu-fpga/rtl/tb_a2fpga_tap_mmio.v
vvp "$OUT/tb.vvp" +VECTORS=firmware/wpu-fpga/test/a21891_vectors.txt \
    > "$OUT/rtl-replay.txt" 2>&1
grep -q 'tb_a2fpga_tap_mmio: PASS' "$OUT/rtl-replay.txt"

echo "== digests =="
echo "host : $(sha256sum "$OUT/host-drain.txt" | cut -d' ' -f1)"
echo "guest: $(sha256sum "$OUT/guest-drain.txt" | cut -d' ' -f1)"
echo "a21891-parity: PASS (host == 65C02/a2emu65 == RTL TB)"

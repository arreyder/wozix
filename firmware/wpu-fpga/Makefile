# Host build + tests for the A2FPGA passive bus-trace core and a2trace CLI.
# C11, no dynamic allocation in the capture/CLI paths, -Wall -Wextra -Werror.
# The vendored vrEmu6502 core (third party) builds with its own -w flags so
# the first-party sources stay warning-clean under the strict flags.
CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -Iinclude
ASAN_CFLAGS := $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g

VENDOR_DIR   := ../../tools/vendor/vrEmu6502/src
VENDOR_FLAGS := -O2 -w -DVR_EMU_6502_STATIC -I$(VENDOR_DIR)

SRC := src/a2fpga_capture.c src/a2fpga_replay.c src/a2fpga_synth.c
HDRS := include/a2fpga_trace.h include/a2fpga_capture.h \
        include/a2fpga_replay.h include/a2fpga_synth.h
CARD_HDR := include/a2fpga_card.h
TEST_SRC   := test/test_a2fpga_trace.c
BRIDGE_SRC := test/test_a2fpga_bridge.c
FUZZ_SRC   := test/test_a2fpga_fuzz.c
CLI_SRC    := src/a2trace_main.c

BULKIO_SRC := src/a2fpga_bulkio.c
BULKIO_HDR := include/a2fpga_bulkio.h
BULKIO_TEST := test/test_a2fpga_bulkio.c
BENCH_SRC  := test/bench_bulkio_ab.c

# A2-1827 (GitHub #18) R/W polarity + visibility matrix + decoupling gate.
GH18_SRC := test/test_a2fpga_gh18.c
GH18_SH  := test/check_gh18.sh

# A2-1862 (GitHub #18) passive cycle-timestamped tap + filter + device
# headroom baseline.
TAP_SRC  := src/a2fpga_passive_tap.c
TAP_HDR  := include/a2fpga_passive_tap.h
TAP_TEST := test/test_a2fpga_passive_tap.c
TAP_SH   := test/run_passive_tap.sh

# A2-1871 (GitHub #18 Phase 2) slot-register MMIO wrapper + 65C02 guest
# helper + C-vs-RTL golden vectors.
MMIO_SRC   := src/a2fpga_tap_mmio.c
MMIO_HDR   := include/a2fpga_tap_mmio.h
GUEST_SRC  := src/a2fpga_tap_guest.c
GUEST_HDR  := include/a2fpga_tap_guest.h
GUEST_TEST := test/test_a2fpga_tap_guest.c

# A2-1891 (GitHub #18 Phase 5) positive-path parity + seed-sweep gate.
PARITY_TEST := test/test_a21891_host.c
PARITY_HDR  := test/a21891_trace.h test/a21891_overflow_trace.h
PARITY_VEC  := test/a21891_vectors.txt
PARITY_OVF_VEC := test/a21891_overflow_vectors.txt

# A2-1886 (GitHub #18 Phase 4) synthesis fit gate + P&R/timing probe.
SYNTH_GATE := test/check_synth_stat.py
PAR_GATE   := test/check_par_fmax.py
PAR_SEEDS  ?= 8
PAR_MIN_MHZ ?= 108
YOSYS   ?= $(shell command -v yosys 2>/dev/null)
NEXTPNR ?= $(shell command -v nextpnr-himbaechel-gowin 2>/dev/null)

# A2-1872 (GitHub #18 Phase 3) 65C02 guest CLI + live-bus drain parity.
TAPCTL_SRC  := guest/a2tapctl.c
TAPCTL_HDR  := include/a2tapctl.h
TAPCTL_HOST := test/test_a2tapctl_host.c
TAPCTL_E2E  := test/test_a2tapctl_e2e.c

# A2-1656 streaming reducer
RDC_SRC   := src/a2fpga_reducer.c
RDC_HDR   := include/a2fpga_reducer.h
RDC_TEST  := test/test_a2fpga_reducer.c
RDC_BENCH := test/bench_reducer_ab.c
RDC_CASES := test/bench_reducer_cases.h
# A2-1679: the vrEmu6502 matched A/B gate form of the reducer benchmark.
EMU65_RDC_TEST := test/a2fpga_emu65_reducer_test.c
CRC32_CORE_TEST := test/crc32_core_host_test.c
TRACE_SRC := src/a2fpga_capture.c src/a2fpga_replay.c
HARNESS_HDR := test/bench_harness.h

# A2-1660 portable SDK + RTL handoff
SDK_SRC    := src/a2fpga_sdk.c
SDK_HDR    := include/a2fpga_sdk.h
SDK_TEST   := test/test_a2fpga_sdk.c
# A2-1674 /bin/fpgabench: the tool core is shared with the guest build.
FB_TEST    := test/fpgabench_host_test.c
FB_CORE    := ../../apps/maux/fpgabench_core.h
RTL_GEN    := test/gen_rtl_vectors.c
MOS_MAUX   := ../../sdk/maux/bin/mos-maux-clang
A2EMU65    ?= $(shell command -v a2emu65 2>/dev/null)

.PHONY: all test test-asan bench rtl-check tap-gate synth-gate par-gate parity-gate gh18-closeout clean

all: test

test: build/test_plain build/test_bridge build/test_fuzz build/a2trace \
      build/test_bulkio build/test_reducer build/test_sdk build/test_fpgabench \
      build/test_emu65_reducer build/test_crc32_core build/test_gh18 \
      build/test_passive_tap build/test_a2fpga_tap_guest \
      build/test_a2tapctl_host build/test_a2tapctl_e2e \
      build/test_a21891_host
	./build/test_plain
	./build/test_bridge
	./build/test_fuzz
	./build/test_bulkio
	./build/test_reducer
	./build/test_sdk
	./build/test_fpgabench
	./build/test_emu65_reducer
	./build/test_crc32_core
	./build/test_gh18
	./build/test_passive_tap
	./build/test_a2fpga_tap_guest
	./build/test_a2tapctl_host
	./build/test_a2tapctl_e2e
	./build/test_a21891_host
	sh test/check_gh18.sh
	python3 -I -B $(SYNTH_GATE) --selftest
	python3 -I -B $(PAR_GATE) --selftest
	sh test/run_rtl_tb.sh --selftest
	sh test/run_cli_e2e.sh ./build/a2trace build/cli

test-asan: build/test_asan build/test_bridge_asan build/test_fuzz_asan \
           build/a2trace_asan build/test_bulkio_asan build/test_reducer_asan \
           build/test_sdk_asan build/test_fpgabench_asan \
           build/test_emu65_reducer_asan build/test_crc32_core_asan \
           build/test_gh18_asan build/test_passive_tap_asan \
           build/test_a2fpga_tap_guest_asan \
           build/test_a2tapctl_host_asan build/test_a2tapctl_e2e_asan \
           build/test_a21891_host_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_bridge_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_fuzz_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_bulkio_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_reducer_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_sdk_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_fpgabench_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_emu65_reducer_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_crc32_core_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_gh18_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_passive_tap_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_a2fpga_tap_guest_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_a2tapctl_host_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_a2tapctl_e2e_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_a21891_host_asan
	ASAN_OPTIONS=detect_leaks=0 sh test/run_cli_e2e.sh ./build/a2trace_asan build/cli-asan

# A2-1891 positive-path parity gate: the committed a2tapctl CLI against
# the tap MMIO model fed the held-out trace, run on the host, on 65C02
# under a2emu65, and through the RTL testbench; all three drained
# outputs must be byte-identical.
# A2-1915: the 65C02 harness links sdk/maux/lib/libmaux.a, so build the
# maux SDK runtime first (a no-op once built; quiet so a fresh tree and a
# warm tree print the same gate output).
parity-gate:
	$(MAKE) -s -C ../.. maux-sdk >/dev/null
	sh ../../scripts/test-a21891-parity.sh

# A2-1903: GitHub #18 closeout -- run the full #18 gate set twice and
# assert the normalized outputs are byte-identical, then print the
# canonical digest (test/run_gh18_closeout.sh).
gh18-closeout:
	sh test/run_gh18_closeout.sh

# A2-1862 cross-validation gate: reproducibility x2 (plain + ASan/UBSan),
# golden-vector determinism + replay, retained-corpus byte-identical
# re-encode, and the optional a2emu65 fetch-sequence cross-check.
tap-gate: build/test_passive_tap build/test_passive_tap_asan
	sh $(TAP_SH) ./build/test_passive_tap ./build/test_passive_tap_asan $(A2EMU65)

# A2-1886 synthesis fit gate: re-run Yosys synth_gowin and fail if the tap
# no longer fits (BSRAM > 4, LUT > 2000, DFF > 1200, or BSRAM not
# inferred). The parser selftest runs in `make test` and needs no yosys.
synth-gate:
	mkdir -p build/synth
	@if [ -n "$(YOSYS)" ]; then \
	  $(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v; hierarchy -top a2fpga_tap_mmio; synth_gowin -family gw2a -json build/synth/synth-gate.json; stat" > build/synth/synth-gate.log 2>&1 && \
	  python3 -I -B $(SYNTH_GATE) build/synth/synth-gate.log; \
	else echo "synth-gate: yosys not installed -- skipped (parser selftest still runs in make test)"; fi

# A2-1886/A2-1891 P&R/timing gate: synthesize rtl/tap_pnr_top.v, then
# place-and-route it for the production GW2AR-18 across $(PAR_SEEDS) seeds
# with nextpnr-himbaechel-gowin and fail if the minimum Fmax drops below
# $(PAR_MIN_MHZ) MHz (2x the 54 MHz clk_logic constraint).
par-gate:
	mkdir -p build/synth
	@if [ -n "$(YOSYS)" ] && [ -n "$(NEXTPNR)" ]; then \
	  $(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/tap_pnr_top.v; hierarchy -top tap_pnr_top; synth_gowin -family gw2a -top tap_pnr_top -json build/synth/tap_pnr_top.json; stat" > build/synth/tap_pnr_top-synth.log 2>&1 || exit 1; \
	  rm -f build/synth/par-seed-*.log; \
	  for s in $$(seq 1 $(PAR_SEEDS)); do \
	    $(NEXTPNR) --device GW2A-LV18QN88C8/I7 --vopt family=GW2A-18C --vopt cst=rtl/tap_pnr_top.cst --json build/synth/tap_pnr_top.json --write build/synth/tap_pnr_seed$$s.json --freq 54 --timing-allow-fail --seed $$s --report build/synth/tap_pnr_seed$$s-report.json > build/synth/par-seed-$$s.log 2>&1 || exit 1; \
	    grep -E "Max frequency" build/synth/par-seed-$$s.log | tail -1; \
	  done; \
	  python3 -I -B $(PAR_GATE) --min-mhz $(PAR_MIN_MHZ) build/synth/par-seed-*.log; \
	else echo "par-gate: yosys/nextpnr-himbaechel-gowin not installed -- skipped"; fi

# Machine-checked RTL handoff: regenerate the golden vectors twice, replay
# them through the models (with an independent SW-oracle check), run the
# Verilog testbench when iverilog/verilator exists, and prove the SDK
# compiles for 65C02 with the pinned toolchain.
rtl-check: build/gen_rtl_vectors build/gen_rtl_vectors_asan build/test_passive_tap \
           build/test_a2fpga_tap_guest build/test_a2tapctl_host build/test_a2tapctl_e2e
	mkdir -p build/rtl-vectors
	./build/gen_rtl_vectors --out build/rtl-vectors/run1.txt
	./build/gen_rtl_vectors --out build/rtl-vectors/run2.txt
	cmp build/rtl-vectors/run1.txt build/rtl-vectors/run2.txt
	./build/gen_rtl_vectors --out build/rtl-vectors/vectors.txt
	./build/gen_rtl_vectors --check build/rtl-vectors/vectors.txt
	ASAN_OPTIONS=detect_leaks=0 ./build/gen_rtl_vectors_asan --out build/rtl-vectors/asan.txt
	cmp build/rtl-vectors/run1.txt build/rtl-vectors/asan.txt
	ASAN_OPTIONS=detect_leaks=0 ./build/gen_rtl_vectors_asan --check build/rtl-vectors/vectors.txt
	./build/test_passive_tap --emit-vectors build/rtl-vectors/tap1.txt
	./build/test_passive_tap --emit-vectors build/rtl-vectors/tap2.txt
	cmp build/rtl-vectors/tap1.txt build/rtl-vectors/tap2.txt
	./build/test_passive_tap --check-vectors build/rtl-vectors/tap1.txt
	./build/test_a2fpga_tap_guest --emit-mmio-vectors build/rtl-vectors/mmio1.txt
	./build/test_a2fpga_tap_guest --emit-mmio-vectors build/rtl-vectors/mmio2.txt
	cmp build/rtl-vectors/mmio1.txt build/rtl-vectors/mmio2.txt
	./build/test_a2fpga_tap_guest --check-mmio-vectors build/rtl-vectors/mmio1.txt
	./build/test_a2tapctl_e2e --emit-vectors-io build/rtl-vectors/e2e-io1.txt --emit-vectors-slot build/rtl-vectors/e2e-slot1.txt
	./build/test_a2tapctl_e2e --emit-vectors-io build/rtl-vectors/e2e-io2.txt --emit-vectors-slot build/rtl-vectors/e2e-slot2.txt
	cmp build/rtl-vectors/e2e-io1.txt build/rtl-vectors/e2e-io2.txt
	cmp build/rtl-vectors/e2e-slot1.txt build/rtl-vectors/e2e-slot2.txt
	@if command -v iverilog >/dev/null 2>&1; then \
	  iverilog -g2001 -o build/rtl-vectors/tb.vvp rtl/a2fpga_regs.v rtl/tb_a2fpga_regs.v && \
	  sh test/run_rtl_tb.sh build/rtl-vectors/tb-regs.log 'tb_a2fpga_regs: PASS' -- vvp build/rtl-vectors/tb.vvp && \
	  iverilog -g2001 -o build/rtl-vectors/tb_tap.vvp rtl/a2fpga_passive_tap.v rtl/tb_a2fpga_passive_tap.v && \
	  sh test/run_rtl_tb.sh build/rtl-vectors/tb-tap.log 'tb_a2fpga_passive_tap: PASS' -- vvp build/rtl-vectors/tb_tap.vvp && \
	  iverilog -g2001 -o build/rtl-vectors/tb_mmio.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/tb_a2fpga_tap_mmio.v && \
	  sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio.vvp +VECTORS=build/rtl-vectors/mmio1.txt && \
	  iverilog -g2001 -DE2E_RING_AW6 -o build/rtl-vectors/tb_mmio_e2e.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/tb_a2fpga_tap_mmio.v && \
	  sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio-e2e-io.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio_e2e.vvp +VECTORS=build/rtl-vectors/e2e-io1.txt && \
	  sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio-e2e-slot.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio_e2e.vvp +VECTORS=build/rtl-vectors/e2e-slot1.txt && \
	  sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio-a21891.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio_e2e.vvp +VECTORS=$(PARITY_VEC) && \
	  iverilog -g2001 -DE2E_RING_AW3 -o build/rtl-vectors/tb_mmio_ovf.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/tb_a2fpga_tap_mmio.v && \
	  sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio-a21896-ovf.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio_ovf.vvp +VECTORS=$(PARITY_OVF_VEC); \
	elif command -v verilator >/dev/null 2>&1; then \
	  verilator --lint-only -Wall rtl/a2fpga_regs.v rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v && \
	  echo "rtl-check: verilator lint OK (install iverilog for the testbench)"; \
	else \
	  echo "rtl-check: iverilog/verilator not installed -- vectors validated against the C models only"; \
	fi
	@if [ -x $(MOS_MAUX) ]; then \
	  $(MOS_MAUX) -Oz -Iinclude -c $(SDK_SRC) -o build/rtl-vectors/a2fpga_sdk_65c02.o && \
	  $(MOS_MAUX) -Oz -Iinclude -c $(GUEST_SRC) -o build/rtl-vectors/a2fpga_tap_guest_65c02.o && \
	  $(MOS_MAUX) -Oz -Iinclude -c $(MMIO_SRC) -o build/rtl-vectors/a2fpga_tap_mmio_65c02.o && \
	  $(MOS_MAUX) -Oz -Iinclude -c $(TAPCTL_SRC) -o build/rtl-vectors/a2tapctl_65c02.o && \
	  $(MOS_MAUX) -Oz -DA2TAPCTL_TARGET -Iinclude -c $(TAPCTL_SRC) -o build/rtl-vectors/a2tapctl_target_65c02.o && \
	  echo "rtl-check: SDK + tap guest/MMIO + a2tapctl 65C02 compile OK"; \
	else \
	  echo "rtl-check: 65C02 toolchain not present -- SDK portability compile skipped"; \
	fi

# Matched A/B cycle benchmark (vrEmu6502 vs the bulkio model), run twice
# for reproducibility and under ASan/UBSan; cross-checks a2emu65 when the
# tool is on PATH.
bench: build/bench_bulkio build/bench_bulkio_asan build/bench_reducer \
       build/bench_reducer_asan
	sh test/run_bulkio_bench.sh ./build/bench_bulkio ./build/bench_bulkio_asan $(A2EMU65)
	sh test/run_reducer_bench.sh ./build/bench_reducer ./build/bench_reducer_asan $(A2EMU65)

build/test_bulkio: $(BULKIO_SRC) $(BULKIO_TEST) $(BULKIO_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(BULKIO_SRC) $(BULKIO_TEST)

build/test_bulkio_asan: $(BULKIO_SRC) $(BULKIO_TEST) $(BULKIO_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(BULKIO_SRC) $(BULKIO_TEST)

build/bench_bulkio: $(BULKIO_SRC) $(BENCH_SRC) build/vrEmu6502.o $(BULKIO_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -I$(VENDOR_DIR) -o $@ $(BULKIO_SRC) $(BENCH_SRC) \
	    build/vrEmu6502.o

build/bench_bulkio_asan: $(BULKIO_SRC) $(BENCH_SRC) build/vrEmu6502_asan.o $(BULKIO_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -I$(VENDOR_DIR) -o $@ $(BULKIO_SRC) $(BENCH_SRC) \
	    build/vrEmu6502_asan.o

# GitHub #18: the reducer links WITHOUT the A2-1652 bulkio engine; it
# shares only the engine-free card vocabulary (a2fpga_card.h).
build/test_reducer: $(RDC_SRC) $(TRACE_SRC) $(RDC_TEST) $(RDC_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(RDC_SRC) $(TRACE_SRC) $(RDC_TEST)

build/test_reducer_asan: $(RDC_SRC) $(TRACE_SRC) $(RDC_TEST) $(RDC_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(RDC_SRC) $(TRACE_SRC) $(RDC_TEST)

build/test_sdk: $(SDK_SRC) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC) $(SDK_TEST) \
               $(SDK_HDR) $(BULKIO_HDR) $(RDC_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SDK_SRC) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC) $(SDK_TEST)

build/test_sdk_asan: $(SDK_SRC) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC) $(SDK_TEST) \
                     $(SDK_HDR) $(BULKIO_HDR) $(RDC_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SDK_SRC) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC) $(SDK_TEST)

build/test_fpgabench: $(SDK_SRC) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC) \
                      $(FB_TEST) $(FB_CORE) $(SDK_HDR) $(BULKIO_HDR) $(RDC_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -I../../apps/maux -o $@ $(SDK_SRC) $(TRACE_SRC) \
	    $(BULKIO_SRC) $(RDC_SRC) $(FB_TEST)

build/test_fpgabench_asan: $(SDK_SRC) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC) \
                           $(FB_TEST) $(FB_CORE) $(SDK_HDR) $(BULKIO_HDR) $(RDC_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -I../../apps/maux -o $@ $(SDK_SRC) $(TRACE_SRC) \
	    $(BULKIO_SRC) $(RDC_SRC) $(FB_TEST)

build/test_emu65_reducer: $(RDC_SRC) $(TRACE_SRC) $(BULKIO_SRC) \
                          $(EMU65_RDC_TEST) $(RDC_CASES) $(HARNESS_HDR) \
                          build/vrEmu6502.o $(RDC_HDR) $(BULKIO_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -Itest -I$(VENDOR_DIR) -o $@ $(RDC_SRC) $(TRACE_SRC) \
	    $(BULKIO_SRC) $(EMU65_RDC_TEST) build/vrEmu6502.o

build/test_emu65_reducer_asan: $(RDC_SRC) $(TRACE_SRC) $(BULKIO_SRC) \
                               $(EMU65_RDC_TEST) $(RDC_CASES) $(HARNESS_HDR) \
                               build/vrEmu6502_asan.o $(RDC_HDR) $(BULKIO_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -Itest -I$(VENDOR_DIR) -o $@ $(RDC_SRC) $(TRACE_SRC) \
	    $(BULKIO_SRC) $(EMU65_RDC_TEST) build/vrEmu6502_asan.o

build/test_crc32_core: $(CRC32_CORE_TEST) ../../apps/maux/crc32_core.h
	mkdir -p build
	$(CC) $(CFLAGS) -I../../apps/maux -o $@ $(CRC32_CORE_TEST)

build/test_crc32_core_asan: $(CRC32_CORE_TEST) ../../apps/maux/crc32_core.h
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -I../../apps/maux -o $@ $(CRC32_CORE_TEST)



build/gen_rtl_vectors: $(RTL_GEN) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC) \
                       $(BULKIO_HDR) $(RDC_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(RTL_GEN) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC)

build/gen_rtl_vectors_asan: $(RTL_GEN) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC) \
                            $(BULKIO_HDR) $(RDC_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(RTL_GEN) $(TRACE_SRC) $(BULKIO_SRC) $(RDC_SRC)

# GitHub #18: the reducer bench links no bulkio engine either.
build/bench_reducer: $(RDC_SRC) $(TRACE_SRC) $(RDC_BENCH) \
                     $(HARNESS_HDR) build/vrEmu6502.o $(RDC_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -Itest -I$(VENDOR_DIR) -o $@ $(RDC_SRC) $(TRACE_SRC) \
	    $(RDC_BENCH) build/vrEmu6502.o

build/bench_reducer_asan: $(RDC_SRC) $(TRACE_SRC) $(RDC_BENCH) \
                          $(HARNESS_HDR) build/vrEmu6502_asan.o $(RDC_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -Itest -I$(VENDOR_DIR) -o $@ $(RDC_SRC) $(TRACE_SRC) \
	    $(RDC_BENCH) build/vrEmu6502_asan.o

build/vrEmu6502.o: $(VENDOR_DIR)/vrEmu6502.c $(VENDOR_DIR)/vrEmu6502.h
	mkdir -p build
	$(CC) $(VENDOR_FLAGS) -c -o $@ $(VENDOR_DIR)/vrEmu6502.c

build/vrEmu6502_asan.o: $(VENDOR_DIR)/vrEmu6502.c $(VENDOR_DIR)/vrEmu6502.h
	mkdir -p build
	$(CC) $(VENDOR_FLAGS) -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -g -c -o $@ $(VENDOR_DIR)/vrEmu6502.c

build/test_gh18: $(SRC) $(GH18_SRC) $(HDRS) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(GH18_SRC)

build/test_gh18_asan: $(SRC) $(GH18_SRC) $(HDRS) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(GH18_SRC)

# A2-1862: the passive tap links the passive capture/replay core plus
# the vendored vrEmu6502 real-trace fixture; it needs no bulkio engine.
build/test_passive_tap: $(TAP_SRC) $(TAP_HDR) $(TRACE_SRC) $(TAP_TEST) \
                        build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) -I$(VENDOR_DIR) -o $@ $(TAP_SRC) $(TRACE_SRC) $(TAP_TEST) \
	    build/vrEmu6502.o

build/test_passive_tap_asan: $(TAP_SRC) $(TAP_HDR) $(TRACE_SRC) $(TAP_TEST) \
                            build/vrEmu6502_asan.o
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -I$(VENDOR_DIR) -o $@ $(TAP_SRC) $(TRACE_SRC) \
	    $(TAP_TEST) build/vrEmu6502_asan.o

build/test_a2fpga_tap_guest: $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                             $(GUEST_TEST) $(MMIO_HDR) $(GUEST_HDR) $(TAP_HDR) \
                             build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) -I$(VENDOR_DIR) -o $@ $(MMIO_SRC) $(GUEST_SRC) \
	    $(TAP_SRC) $(TRACE_SRC) $(GUEST_TEST) build/vrEmu6502.o

build/test_a2fpga_tap_guest_asan: $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                                  $(GUEST_TEST) $(MMIO_HDR) $(GUEST_HDR) $(TAP_HDR) \
                                  build/vrEmu6502_asan.o
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -I$(VENDOR_DIR) -o $@ $(MMIO_SRC) $(GUEST_SRC) \
	    $(TAP_SRC) $(TRACE_SRC) $(GUEST_TEST) build/vrEmu6502_asan.o

build/test_a2tapctl_host: $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                          $(TAPCTL_SRC) $(TAPCTL_HOST) $(TAPCTL_HDR) \
                          $(MMIO_HDR) $(GUEST_HDR) $(TAP_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
	    $(TAPCTL_SRC) $(TAPCTL_HOST)

build/test_a2tapctl_host_asan: $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                               $(TAPCTL_SRC) $(TAPCTL_HOST) $(TAPCTL_HDR) \
                               $(MMIO_HDR) $(GUEST_HDR) $(TAP_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) \
	    $(TRACE_SRC) $(TAPCTL_SRC) $(TAPCTL_HOST)

build/test_a2tapctl_e2e: $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                         $(TAPCTL_E2E) $(TAPCTL_HDR) $(MMIO_HDR) $(GUEST_HDR) \
                         $(TAP_HDR) build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) -I$(VENDOR_DIR) -o $@ $(MMIO_SRC) $(GUEST_SRC) \
	    $(TAP_SRC) $(TRACE_SRC) $(TAPCTL_E2E) build/vrEmu6502.o

build/test_a2tapctl_e2e_asan: $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                              $(TAPCTL_E2E) $(TAPCTL_HDR) $(MMIO_HDR) \
                              $(GUEST_HDR) $(TAP_HDR) build/vrEmu6502_asan.o
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -I$(VENDOR_DIR) -o $@ $(MMIO_SRC) $(GUEST_SRC) \
	    $(TAP_SRC) $(TRACE_SRC) $(TAPCTL_E2E) build/vrEmu6502_asan.o

build/test_a21891_host: $(PARITY_TEST) $(PARITY_HDR) $(MMIO_SRC) $(GUEST_SRC) \
                        $(TAP_SRC) $(TRACE_SRC) $(TAPCTL_SRC) $(TAPCTL_HDR) \
                        $(MMIO_HDR) $(GUEST_HDR) $(TAP_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PARITY_TEST) $(TAPCTL_SRC) $(MMIO_SRC) \
	    $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC)

build/test_a21891_host_asan: $(PARITY_TEST) $(PARITY_HDR) $(MMIO_SRC) \
                             $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                             $(TAPCTL_SRC) $(TAPCTL_HDR) $(MMIO_HDR) \
                             $(GUEST_HDR) $(TAP_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PARITY_TEST) $(TAPCTL_SRC) $(MMIO_SRC) \
	    $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC)

build/test_plain: $(SRC) $(TEST_SRC) $(HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(TEST_SRC)

build/test_bridge: $(SRC) $(BRIDGE_SRC) build/vrEmu6502.o $(HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -I$(VENDOR_DIR) \
	    -o $@ $(SRC) $(BRIDGE_SRC) build/vrEmu6502.o

build/test_fuzz: $(SRC) $(FUZZ_SRC) $(HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(FUZZ_SRC)

build/a2trace: $(SRC) $(CLI_SRC) $(HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(CLI_SRC)

build/test_asan: $(SRC) $(TEST_SRC) $(HDRS)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(TEST_SRC)

build/test_bridge_asan: $(SRC) $(BRIDGE_SRC) build/vrEmu6502_asan.o $(HDRS)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -I$(VENDOR_DIR) \
	    -o $@ $(SRC) $(BRIDGE_SRC) build/vrEmu6502_asan.o

build/test_fuzz_asan: $(SRC) $(FUZZ_SRC) $(HDRS)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(FUZZ_SRC)

build/a2trace_asan: $(SRC) $(CLI_SRC) $(HDRS)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(CLI_SRC)

clean:
	rm -rf build

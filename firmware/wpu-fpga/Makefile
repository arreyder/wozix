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

# A2-3799 (GitHub #51) flight recorder / hardware profiler on the #18 tap.
FLIGHT_SRC := src/a2fpga_flight_recorder.c
FLIGHT_HDR := include/a2fpga_flight_recorder.h
FLIGHT_TEST := test/test_a2fpga_flight_recorder.c
FLIGHT_RTL := rtl/a2fpga_flight_recorder.v
FLIGHT_TB  := rtl/tb_a2fpga_flight_recorder.v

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
COP_RASTER_SEEDS ?= 3
COP_RING9_SEEDS  ?= 8
FR_SEEDS   ?= 3
YOSYS   ?= $(shell command -v yosys 2>/dev/null)
NEXTPNR ?= $(shell command -v nextpnr-himbaechel-gowin 2>/dev/null)
VERILATOR ?= $(shell command -v verilator 2>/dev/null)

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

# A2-1863 (GitHub #19) proactive bus-observed accelerator
PRO_SRC   := src/a2fpga_proactive.c
PRO_HDR   := include/a2fpga_proactive.h
PRO_TEST  := test/test_a2fpga_proactive.c
PRO_BENCH := test/bench_proactive_ab.c
PRO_CASES := test/bench_proactive_cases.h
PRO_VEC_GEN := test/gen_proactive_vectors.c
PRO_SDK_SRC  := src/a2fpga_proactive_sdk.c
PRO_SDK_HDR  := include/a2fpga_proactive_sdk.h
PRO_TRACE_HDR := include/a2fpga_proactive_trace.h
PRO_SDK_TEST := test/test_a2fpga_proactive_sdk.c
PRO_FS_SRC   := src/a2fpga_proactive_fs.c
PRO_FS_HDR   := include/a2fpga_proactive_fs.h
PRO_FS_TEST  := test/test_a2fpga_proactive_fs.c
# A2-3786 production wc -l + CRC-32 FS snoop tests + EMU workload
PRO_WC_TEST   := test/test_a2fpga_proactive_wc_crc.c
PRO_WC_GUEST  := test/wc_crc_guest.c
PRO_WC_EMU    := test/test_wc_crc_emu.c
PRO_WC_REPORT := test/wc_crc_report.py
# gh#52 speculative bounded newline-offset index tests + benchmark
PRO_LINE_TEST := test/test_a2fpga_proactive_line_index.c
PRO_LINE_BENCH := test/bench_line_index.c
PRO_TRACE_TEST := test/test_proactive_trace_parity.c
PRO_RTL   := rtl/a2fpga_proactive.v
PRO_TB    := rtl/tb_a2fpga_proactive.v
PRO_SDK_GUEST  := test/proactive_sdk_guest.c
PRO_TRACE_GUEST := test/proactive_sdk_guest_trace.c
PRO_SDK_START  := test/proactive_sdk_start.s
PRO_SDK_RT     := test/proactive_sdk_rt.s
PRO_SDK_EMU    := test/test_proactive_sdk_emu.c
PRO_SDK_SCRIPT := test/run_proactive_sdk_emu.sh
# A2-3703 chained 512 B-block workload evaluation (C model + RTL + EMU)
CHAIN_TEST      := test/test_a2fpga_chained_workload.c
CHAIN_CPU_BENCH := test/bench_chained_cpu.c
CHAIN_GUEST     := test/chained_workload_guest.c
CHAIN_EMU       := test/test_chained_workload_emu.c
CHAIN_RTL_TB    := rtl/tb_a2fpga_proactive_chained_workload.v
CHAIN_REPORT    := test/chained_workload_report.py
PRO_LLVM  := ../../toolchains/.install/llvm-mos-repaired
PRO_LLD   := $(PRO_LLVM)/bin/ld.lld
PRO_RT_LIBS := $(PRO_LLVM)/mos-platform/common/lib/libinit-stack.a \
               $(PRO_LLVM)/mos-platform/common/lib/libcrt.a \
               $(PRO_LLVM)/lib/clang/24/lib/mos-unknown-unknown/libclang_rt.builtins.a
PRO_RC_DEFS := $(foreach i,0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 \
               20 21 22 23 24 25 26 27 28 29 30 31,--defsym=__rc$(i)=$(i))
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

.PHONY: raster-check raster-synth coproc-bank2-check coproc-raster-pnr coproc-shim-check hdmi-overlay-check coproc-ring9-pnr a2n20v2-fullcard-synth
.PHONY: all test test-asan bench rtl-check tap-gate flight-recorder-gate flight-recorder-synth flight-recorder-pnr synth-gate par-gate parity-gate synth-gowin coproc-check coproc-pnr gh18-closeout fullcard-timing clean multired-check chain-check chained-workload-check wc-crc-check

all: test

test: build/test_plain build/test_bridge build/test_fuzz build/a2trace \
      build/test_bulkio build/test_reducer build/test_sdk build/test_fpgabench \
      build/test_emu65_reducer build/test_crc32_core build/test_gh18 \
      build/test_passive_tap build/test_a2fpga_tap_guest \
      build/test_flight_recorder \
      build/test_a2tapctl_host build/test_a2tapctl_e2e \
      build/test_a21891_host \
      build/test_proactive build/test_proactive_seq build/test_proactive_sdk \
      build/test_proactive_trace_parity build/test_a2fpga_coproc_window \
      build/test_proactive_multired build/test_proactive_chain \
      build/test_chained_workload build/bench_chained_cpu \
      build/test_proactive_fs build/test_proactive_wc_crc \
      build/test_proactive_line_index build/bench_line_index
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
	./build/test_flight_recorder
	./build/test_a2tapctl_host
	./build/test_a2tapctl_e2e
	./build/test_a21891_host
	./build/test_proactive
	./build/test_proactive_seq
	./build/test_proactive_sdk
	./build/test_proactive_trace_parity
	./build/test_a2fpga_coproc_window
	./build/test_proactive_multired
	./build/test_proactive_chain
	./build/test_chained_workload
	./build/bench_chained_cpu
	./build/test_proactive_fs
	./build/test_proactive_wc_crc
	./build/test_proactive_line_index
	./build/bench_line_index
	python3 -I -B test/bench_zero_copy_cycles.py
	python3 -I -B test/bench_zero_copy_cycles.py --negative-control
	sh test/check_gh18.sh
	python3 -I -B $(SYNTH_GATE) --selftest
	python3 -I -B $(PAR_GATE) --selftest
	python3 -I -B test/check_coproc_pnr.py --selftest
	sh test/check-gowin-fit-selftest.sh
	sh test/check-gowin-timing-selftest.sh
	sh test/run_rtl_tb.sh --selftest
	python3 -I -B test/check-probe-labels.py
	sh test/check-fullcard-timing.sh --selftest
	@if [ -n "$(VERILATOR)" ]; then \
	  $(MAKE) --no-print-directory coproc-shim-check; \
	else \
	  echo "coproc-shim-check: optional Verilator lint/TB not run (verilator absent; explicit target requires it)"; \
	fi
	sh test/run_cli_e2e.sh ./build/a2trace build/cli

test-asan: build/test_asan build/test_bridge_asan build/test_fuzz_asan \
           build/a2trace_asan build/test_bulkio_asan build/test_reducer_asan \
           build/test_sdk_asan build/test_fpgabench_asan \
           build/test_emu65_reducer_asan build/test_crc32_core_asan \
           build/test_gh18_asan build/test_passive_tap_asan \
           build/test_a2fpga_tap_guest_asan \
           build/test_flight_recorder_asan \
           build/test_a2tapctl_host_asan build/test_a2tapctl_e2e_asan \
           build/test_a21891_host_asan \
           build/test_proactive_asan build/test_proactive_seq_asan \
           build/test_proactive_sdk_asan build/test_proactive_trace_parity_asan \
           build/test_a2fpga_coproc_window_asan build/test_proactive_chain_asan \
           build/test_chained_workload_asan build/test_proactive_fs_asan \
           build/test_proactive_wc_crc_asan \
           build/test_proactive_line_index_asan build/bench_line_index_asan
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
	ASAN_OPTIONS=detect_leaks=0 ./build/test_flight_recorder_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_a2tapctl_host_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_a2tapctl_e2e_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_a21891_host_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_proactive_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_proactive_seq_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_proactive_sdk_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_proactive_trace_parity_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_a2fpga_coproc_window_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_proactive_chain_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_chained_workload_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_proactive_fs_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_proactive_wc_crc_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_proactive_line_index_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/bench_line_index_asan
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
	$(MAKE) --no-print-directory flight-recorder-gate

# A2-3799 (GitHub #51): deterministic pre-event ring/profile model x2
# (plain + ASan/UBSan) and MAME 0.285 oracle CLI checks.
flight-recorder-gate: build/test_flight_recorder build/test_flight_recorder_asan build/a2trace
	sh test/run_flight_recorder.sh ./build/test_flight_recorder \
	    ./build/test_flight_recorder_asan ./build/a2trace \
	    ../../internal/prof/testdata/proftest.trace
	$(MAKE) --no-print-directory flight-recorder-synth

# A2-3799 synthesis fit gate. The wrapper adds 32 x 16-bit profile counters
# on top of the #18 tap, so its justified LUT budget is 2200 (measured 2093,
# still 17% of the 12,176 free A2N20v2 LUT4 vs the 2000 cap for the bare
# tap); BSRAM stays <= 4 and DFF <= 1200. The LFSR P&R probe itself stays
# inside the unadjusted #18 budget (measured 1999 LUT / 936 DFF / 4 BSRAM).
flight-recorder-synth:
	mkdir -p build/synth
	@test -n "$(YOSYS)" || { echo "flight-recorder-synth: yosys not installed (required)" >&2; exit 2; }
	$(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v $(FLIGHT_RTL); hierarchy -top a2fpga_flight_recorder; synth_gowin -family gw2a -top a2fpga_flight_recorder -json build/synth/flight-recorder-synth.json; stat" > build/synth/flight-recorder-synth.log 2>&1
	python3 -I -B $(SYNTH_GATE) --lut-max 2200 build/synth/flight-recorder-synth.log
	$(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v $(FLIGHT_RTL) rtl/flight_recorder_pnr_top.v; hierarchy -top flight_recorder_pnr_top; synth_gowin -family gw2a -top flight_recorder_pnr_top -json build/synth/flight_recorder_pnr_top.json; stat" > build/synth/flight-recorder-pnr-synth.log 2>&1
	python3 -I -B $(SYNTH_GATE) build/synth/flight-recorder-pnr-synth.log

# NON-DEPLOYABLE-PROBE: synthesize flight_recorder_pnr_top.v and run
# nextpnr over $(FR_SEEDS) seeds; fails on fit or min Fmax < 2x 54 MHz.
flight-recorder-pnr: flight-recorder-synth
	@echo "flight-recorder-pnr: NON-DEPLOYABLE-PROBE (standalone LFSR probe; not full-card a2fpga_core timing; never flash)"
	@if [ -n "$(YOSYS)" ] && [ -n "$(NEXTPNR)" ]; then \
	  rm -f build/synth/flight-recorder-seed-*.log; \
	  for s in $$(seq 1 $(FR_SEEDS)); do \
	    $(NEXTPNR) --device GW2A-LV18QN88C8/I7 --vopt family=GW2A-18C --vopt cst=rtl/flight_recorder_pnr_top.cst --json build/synth/flight_recorder_pnr_top.json --write build/synth/flight_recorder_seed$$s.json --freq 54 --timing-allow-fail --seed $$s --report build/synth/flight_recorder_seed$$s-report.json > build/synth/flight-recorder-seed-$$s.log 2>&1 || exit 1; \
	    grep -E "Max frequency" build/synth/flight-recorder-seed-$$s.log | tail -1; \
	  done; \
	  python3 -I -B $(COPROC_GATE) --stat build/synth/flight-recorder-pnr-synth.log --seeds build/synth/flight-recorder-seed-*.log; \
	else echo "flight-recorder-pnr: yosys/nextpnr-himbaechel-gowin not installed -- skipped"; fi

# A2-1886 synthesis fit gate: re-run Yosys synth_gowin and fail if the tap
# no longer fits (BSRAM > 4, LUT > 2000, DFF > 1200, or BSRAM not
# inferred). The parser selftest runs in `make test` and needs no yosys.
synth-gate:
	mkdir -p build/synth
	@test -n "$(YOSYS)" || { echo "synth-gate: yosys not installed (required)" >&2; exit 2; }
	$(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v; hierarchy -top a2fpga_tap_mmio; synth_gowin -family gw2a -json build/synth/synth-gate.json; stat" > build/synth/synth-gate.log 2>&1
	python3 -I -B $(SYNTH_GATE) build/synth/synth-gate.log

# A2-1886/A2-1891 P&R/timing gate: synthesize rtl/tap_pnr_top.v, then
# place-and-route it for the production GW2AR-18 across $(PAR_SEEDS) seeds
# with nextpnr-himbaechel-gowin and fail if the minimum Fmax drops below
# $(PAR_MIN_MHZ) MHz (2x the 54 MHz clk_logic constraint).
par-gate:
	mkdir -p build/synth
	@echo "par-gate: NON-DEPLOYABLE-PROBE (standalone LFSR probe; not full-card a2fpga_core timing; never flash)"
	@if [ -n "$(YOSYS)" ] && [ -n "$(NEXTPNR)" ]; then \
	  $(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/tap_pnr_top.v; hierarchy -top tap_pnr_top; synth_gowin -family gw2a -top tap_pnr_top -json build/synth/tap_pnr_top.json; stat" > build/synth/tap_pnr_top-synth.log 2>&1 || exit 1; \
	  rm -f build/synth/par-seed-*.log; \
	  for s in $$(seq 1 $(PAR_SEEDS)); do \
	    $(NEXTPNR) --device GW2A-LV18QN88C8/I7 --vopt family=GW2A-18C --vopt cst=rtl/tap_pnr_top.cst --json build/synth/tap_pnr_top.json --write build/synth/tap_pnr_seed$$s.json --freq 54 --timing-allow-fail --seed $$s --report build/synth/tap_pnr_seed$$s-report.json > build/synth/par-seed-$$s.log 2>&1 || exit 1; \
	    grep -E "Max frequency" build/synth/par-seed-$$s.log | tail -1; \
	  done; \
	  if command -v gowin_pack >/dev/null 2>&1; then \
	    gowin_pack -d GW2A-18C -o build/synth/tap_pnr-NON-DEPLOYABLE-PROBE.fs build/synth/tap_pnr_seed1.json && \
	    echo "par-gate: NON-DEPLOYABLE-PROBE bitstream build/synth/tap_pnr-NON-DEPLOYABLE-PROBE.fs (never flash)"; \
	  else echo "par-gate: gowin_pack absent -- no probe bitstream written"; fi; \
	  python3 -I -B $(PAR_GATE) --min-mhz $(PAR_MIN_MHZ) build/synth/par-seed-*.log; \
	else echo "par-gate: yosys/nextpnr-himbaechel-gowin not installed -- skipped"; fi

# A2-1902 unified coproc gates: iverilog coexistence cosim (tap + proactive
# on one bus stream, non-interference) and the yosys/nextpnr fit + 5-seed
# timing closure against the A2N20v2 free budget (<=5 BSRAM: tap 4 +
# proactive 1, 6 free of 46 GW2AR-18 blocks; <=35% free LUTs, <=25% free
# FFs, min Fmax >= 108 MHz).
COPROC_GATE := test/check_coproc_pnr.py

# GitHub #18 Gate 1: the full-card integrated timing boundary.  Always
# SKIP/BLOCKED while the a2fpga_core card top / Gowin EDA are absent;
# never PASS (the standalone probe numbers are NON-DEPLOYABLE-PROBE).
fullcard-timing:
	sh test/check-fullcard-timing.sh

# Red-first gate for the five integrated single-slot RTL invariants:
# the clean bench must PASS and five source mutants must each be caught
# by their designated INV tag.
coproc-invariants:
	python3 -I -B test/check-coproc-invariants.py

coproc-check:
	mkdir -p build
	@if command -v iverilog >/dev/null 2>&1; then \
	  iverilog -g2005 -o build/coproc.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v rtl/a2fpga_raster.v rtl/a2fpga_coproc_top.v rtl/tb_a2fpga_coproc_top.v && \
	  vvp build/coproc.vvp | tee build/coproc-rtl.log | grep -q "coproc-top: PASS"; \
	else echo "coproc-check: iverilog not installed -- skipped"; fi

coproc-pnr:
	mkdir -p build/synth
	@echo "coproc-pnr: NON-DEPLOYABLE-PROBE (standalone LFSR probe; not full-card a2fpga_core timing; never flash)"
	@if [ -n "$(YOSYS)" ] && [ -n "$(NEXTPNR)" ]; then \
	  $(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v rtl/a2fpga_raster.v rtl/a2fpga_coproc_top.v rtl/coproc_pnr_top.v; hierarchy -top coproc_pnr_top; synth_gowin -family gw2a -top coproc_pnr_top -json build/synth/coproc_pnr_top.json; stat" > build/synth/coproc-synth.log 2>&1 || exit 1; \
	  rm -f build/synth/coproc-seed-*.log; \
	  jobs=$${A2_MAKE_JOBS:-4}; \
	  case "$$jobs" in ''|*[!0-9]*|0) jobs=4;; esac; \
	  printf '%s\n' $$(seq 1 $(PAR_SEEDS)) | \
	    xargs -P "$$jobs" -I{} sh -c 's="$$1"; $(NEXTPNR) --device GW2A-LV18QN88C8/I7 --vopt family=GW2A-18C --vopt cst=rtl/coproc_pnr_top.cst --json build/synth/coproc_pnr_top.json --write build/synth/coproc_seed$$s.json --freq 54 --timing-allow-fail --seed $$s --report build/synth/coproc_seed$$s-report.json > build/synth/coproc-seed-$$s.log 2>&1' _ {} || exit 1; \
	  for s in $$(seq 1 $(PAR_SEEDS)); do \
	    grep -E "Max frequency" build/synth/coproc-seed-$$s.log | tail -1; \
	  done; \
	  if command -v gowin_pack >/dev/null 2>&1; then \
	    gowin_pack -d GW2A-18C -o build/synth/coproc_pnr-NON-DEPLOYABLE-PROBE.fs build/synth/coproc_seed1.json && \
	    echo "coproc-pnr: NON-DEPLOYABLE-PROBE bitstream build/synth/coproc_pnr-NON-DEPLOYABLE-PROBE.fs (never flash)"; \
	  else echo "coproc-pnr: gowin_pack absent -- no probe bitstream written"; fi; \
	  python3 -I -B $(COPROC_GATE) --stat build/synth/coproc-synth.log --seeds build/synth/coproc-seed-*.log; \
	else echo "coproc-pnr: yosys/nextpnr-himbaechel-gowin not installed -- skipped"; fi

# A2-4138 (GitHub #69 Slice 2) integrated tap + proactive + Bank-2
# rasterizer P&R/timing probe.  RING_AW defaults to 9 (512-record tap =
# 2 BSRAM) so tap(2)+proactive(1)+raster(2) = 5 BSRAM fits the 6-free
# classic A2N20v2 budget (<=5 gate cap); RING_AW=10 shipping default
# integrated measures 7 BSRAM (over free budget by 1) and is documented
# separately in rtl/README.md.  Gate checks LUT<=4261, DFF<=2880,
# BSRAM<=5, min Fmax>=108 MHz across COP_RASTER_SEEDS seeds.
coproc-raster-pnr:
	mkdir -p build/synth
	@echo "coproc-raster-pnr: NON-DEPLOYABLE-PROBE (integrated tap+proactive+Bank-2 raster; RING_AW=9 resource-closed profile; not full-card a2fpga_core timing; never flash)"
	@if [ -n "$(YOSYS)" ] && [ -n "$(NEXTPNR)" ]; then \
	  $(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v rtl/a2fpga_raster.v rtl/a2fpga_coproc_top.v rtl/coproc_raster_pnr_top.v; chparam -set RING_AW 9 coproc_raster_pnr_top; hierarchy -top coproc_raster_pnr_top; synth_gowin -family gw2a -top coproc_raster_pnr_top -json build/synth/coproc_raster_pnr_top.json; stat" > build/synth/coproc-raster-synth.log 2>&1 || exit 1; \
	  rm -f build/synth/coproc-raster-seed-*.log; \
	  for s in $$(seq 1 $(COP_RASTER_SEEDS)); do \
	    $(NEXTPNR) --device GW2A-LV18QN88C8/I7 --vopt family=GW2A-18C --vopt cst=rtl/coproc_raster_pnr_top.cst --json build/synth/coproc_raster_pnr_top.json --write build/synth/coproc-raster-seed$$s.json --freq 54 --timing-allow-fail --seed $$s --report build/synth/coproc-raster-seed$$s-report.json > build/synth/coproc-raster-seed-$$s.log 2>&1 || exit 1; \
	    grep -E "Max frequency" build/synth/coproc-raster-seed-$$s.log | tail -1; \
	  done; \
	  python3 -I -B $(COPROC_GATE) --stat build/synth/coproc-raster-synth.log --seeds build/synth/coproc-raster-seed-*.log; \
	else echo "coproc-raster-pnr: yosys/nextpnr-himbaechel-gowin not installed -- skipped"; fi

# A2-4182/A2-4196: Verilator lint + stub-interface timing sim
# for a2n20v2_coproc_shim.sv (local synchronous phi0 edge detectors from
# a2bus_if.phi0, with legacy phi0_posedge/negedge forced 0; write-data
# capture/passive snoop on the local falling edge; 0-cycle ENABLE_RASTER=0
# overlay bypass).
# The explicit target is fail-closed when verilator is absent; `make test`
# invokes it only when $(VERILATOR) is found, matching the existing optional
# verilator-lint policy in rtl-check/raster-check so portable CI images (which
# intentionally omit optional verilator) still run the baseline test suite.
COPROC_SHIM_RTL := rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v \
                   rtl/a2fpga_proactive.v rtl/a2fpga_raster.v \
                   rtl/a2fpga_hdmi_overlay.v rtl/a2fpga_coproc_top.v
COPROC_SHIM_STUB := rtl/a2n20v2_coproc_stub_ifs.sv
COPROC_SHIM_SRC := rtl/a2n20v2_coproc_shim.sv
COPROC_SHIM_TB := rtl/tb_a2n20v2_coproc_shim.sv
COPROC_SHIM_VFLAGS := -Wall -Wno-DECLFILENAME -Wno-PINMISSING \
                      -Wno-PINCONNECTEMPTY -Wno-UNDRIVEN

coproc-shim-check: $(COPROC_SHIM_RTL) $(COPROC_SHIM_STUB) $(COPROC_SHIM_SRC) $(COPROC_SHIM_TB)
	@[ -n "$(VERILATOR)" ] || { echo "coproc-shim-check: verilator not installed (required)" >&2; exit 2; }
	mkdir -p build/shim
	"$(VERILATOR)" --lint-only $(COPROC_SHIM_VFLAGS) --top-module a2n20v2_coproc_shim $(COPROC_SHIM_STUB) $(COPROC_SHIM_RTL) $(COPROC_SHIM_SRC) --Mdir build/shim/lint
	"$(VERILATOR)" --binary --timing --timescale 1ns/1ps $(COPROC_SHIM_VFLAGS) --top-module tb_a2n20v2_coproc_shim $(COPROC_SHIM_STUB) $(COPROC_SHIM_RTL) $(COPROC_SHIM_SRC) $(COPROC_SHIM_TB) --Mdir build/shim/sim -o tb_a2n20v2_coproc_shim
	./build/shim/sim/tb_a2n20v2_coproc_shim | tee build/shim/sim.log
	grep -q "TB_COPROC_SHIM PASS" build/shim/sim.log
	@echo "coproc-shim-check: PASS (Verilator lint + zero-legacy-strobe local-edge MMIO/tap/proactive/raster/overlay, 0-cycle bypass)"

# A2-4176/A2-4210 (GitHub #69 Slice 3 + Config 2) integrated coproc_top +
# HDMI overlay: exact 3-frame 161,280-pixel Config-2 HDMI wireframe
# evidence (280x192 1-bpp, 2x2 onto the exact 560x384 Apple window,
# RING_AW=10 tap + proactive + MB4 coexistence), 9-bit X, palette/bypass/
# 160x96/140x192 geometry, Verilator lint and Yosys GW2A 0 BSRAM/0 DSP.
hdmi-overlay-check: $(RASTER_RTL) $(RASTER_REF) rtl/a2fpga_hdmi_overlay.v rtl/tb_a2fpga_hdmi_overlay.v coproc-shim-check
	@command -v iverilog >/dev/null 2>&1 || { echo "hdmi-overlay-check: iverilog not installed (required)" >&2; exit 2; }
	@[ -n "$(VERILATOR)" ] || { echo "hdmi-overlay-check: verilator not installed (required)" >&2; exit 2; }
	@command -v yosys >/dev/null 2>&1 || { echo "hdmi-overlay-check: yosys not installed (required)" >&2; exit 2; }
	mkdir -p build/raster
	$(CC) $(CFLAGS) -Wno-unused-function -o build/raster/raster_ref $(RASTER_REF)
	./build/raster/raster_ref gen build/raster/a2-4176_prog.hex build/raster/a2-4176_ref.txt
	iverilog -g2005 -o build/raster/a2-4176_hdmi.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v $(RASTER_RTL) rtl/a2fpga_coproc_top.v rtl/a2fpga_hdmi_overlay.v rtl/tb_a2fpga_hdmi_overlay.v
	vvp -n build/raster/a2-4176_hdmi.vvp +prog=build/raster/a2-4176_prog.hex +dump=build/raster/a2-4176_hdmi_dump.txt | tee build/raster/a2-4176_hdmi.log | grep -v WARNING
	grep -q "TB_HDMI_OVERLAY PASS" build/raster/a2-4176_hdmi.log
	./build/raster/raster_ref cmp build/raster/a2-4176_ref.txt build/raster/a2-4176_hdmi_dump.txt build/raster/a2-4176_hdmi_frame
	"$(VERILATOR)" --lint-only -Wall rtl/a2fpga_hdmi_overlay.v
	"$(VERILATOR)" --lint-only -Wall -GSRC_W=160 -GSRC_H=96 -GSCALE_X=4 -GSCALE_Y=4 rtl/a2fpga_hdmi_overlay.v
	"$(VERILATOR)" --lint-only -Wall -GSRC_W=140 -GSRC_H=192 -GSCALE_X=4 -GSCALE_Y=2 rtl/a2fpga_hdmi_overlay.v
	yosys -Q -p "read_verilog rtl/a2fpga_hdmi_overlay.v; synth_gowin -family gw2a -top a2fpga_hdmi_overlay; stat" > build/raster/a2-4176_overlay_synth.log 2>&1
	@b=$$(awk '/Printing statistics/{f=1} f && $$1 ~ /^(DPB|SDPB|DPX9B|SDPX9B|SP|SPX9)$$/ {n+=$$2} END{print n+0}' build/raster/a2-4176_overlay_synth.log); 	 d=$$(awk '/Printing statistics/{f=1} f && $$1 ~ /^(MULT|MULTALU|MULTADDALU|ALU54D|PADD)$$/ {n+=$$2} END{print n+0}' build/raster/a2-4176_overlay_synth.log); 	 l=$$(awk '/Printing statistics/{f=1} f && $$1 ~ /^LUT[1-4]$$/ {n+=$$2} END{print n+0}' build/raster/a2-4176_overlay_synth.log); 	 echo "hdmi-overlay-check: yosys bsram=$$b dsp=$$d lut=$$l"; 	 test "$$l" -gt 0 && test "$$b" -eq 0 && test "$$d" -eq 0
	@echo "hdmi-overlay-check: PASS (161,280/161,280 HDMI pixels Config 2 280x192, 2x2 exact 560x384 window, palette/bypass/160x96/140x192, RING_AW=10 tap+proactive+MB4 coexistence, 0 BSRAM/0 DSP)"

# A2-4176 (gh#69 Slice 3) RING_AW=9 integrated coproc_top + HDMI
# overlay 8-seed nextpnr probe gate.  Owner-approved Option 1 (GH #69
# comment 8189410175, 2026-12-29 08:50 CST): this integrated probe only
# uses --lut-pct 50 (6,088 LUT1-4 cap); check_coproc_pnr.py default and
# legacy coproc-pnr/coproc-raster-pnr retain the 35% (4,261) baseline.
coproc-ring9-pnr:
	mkdir -p build/synth
	@echo "coproc-ring9-pnr: NON-DEPLOYABLE-PROBE (integrated RING_AW=9 tap+proactive+raster+HDMI overlay, 8+ nextpnr seeds; NOT full-card a2n20v2 timing closure; never flash)"
	@if [ -n "$(YOSYS)" ] && [ -n "$(NEXTPNR)" ]; then \
	  $(YOSYS) -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v rtl/a2fpga_raster.v rtl/a2fpga_hdmi_overlay.v rtl/a2fpga_coproc_top.v rtl/coproc_ring9_overlay_pnr_top.v; chparam -set RING_AW 9 coproc_ring9_overlay_pnr_top; hierarchy -top coproc_ring9_overlay_pnr_top; synth_gowin -family gw2a -top coproc_ring9_overlay_pnr_top -json build/synth/coproc_ring9_overlay_pnr_top.json; stat" > build/synth/coproc-ring9-synth.log 2>&1 || exit 1; \
	  rm -f build/synth/coproc-ring9-seed-*.log; \
	  jobs=$${A2_MAKE_JOBS:-4}; \
	  case "$$jobs" in ''|*[!0-9]*|0) jobs=4;; esac; \
	  printf '%s\n' $$(seq 1 $(COP_RING9_SEEDS)) | \
	    xargs -P "$$jobs" -I{} sh -c 's="$$1"; $(NEXTPNR) --device GW2A-LV18QN88C8/I7 --vopt family=GW2A-18C --vopt cst=rtl/coproc_ring9_overlay_pnr_top.cst --json build/synth/coproc_ring9_overlay_pnr_top.json --write build/synth/coproc-ring9-seed$$s.json --freq 54 --timing-allow-fail --seed $$s --report build/synth/coproc-ring9-seed$$s-report.json > build/synth/coproc-ring9-seed-$$s.log 2>&1' _ {} || exit 1; \
	  for s in $$(seq 1 $(COP_RING9_SEEDS)); do \
	    grep -E "Max frequency" build/synth/coproc-ring9-seed-$$s.log | tail -1; \
	  done; \
	  python3 -I -B $(COPROC_GATE) --lut-pct 50 --stat build/synth/coproc-ring9-synth.log --seeds build/synth/coproc-ring9-seed-*.log; \
	else echo "coproc-ring9-pnr: yosys/nextpnr-himbaechel-gowin not installed -- skipped"; fi

a2n20v2-fullcard-synth:
	sh synth/run_a2n20v2_ring9_gowin.sh

# Machine-checked RTL handoff: regenerate the golden vectors twice, replay
# them through the models (with an independent SW-oracle check), run the
# Verilog testbench when iverilog/verilator exists, and prove the SDK
# compiles for 65C02 with the pinned toolchain.
rtl-check: build/gen_rtl_vectors build/gen_rtl_vectors_asan build/test_passive_tap \
           build/test_a2fpga_tap_guest build/test_flight_recorder \
           build/test_a2tapctl_host build/test_a2tapctl_e2e \
           build/gen_proactive_vectors build/gen_proactive_vectors_asan \
           build/test_proactive_trace_parity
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
	# A2-1868: proactive RTL golden vectors (C contract) + cosim
	rm -rf build/proactive-vectors
	mkdir -p build/proactive-vectors/a build/proactive-vectors/b \
	         build/proactive-vectors/asan build/proactive-vectors/heldout
	./build/gen_proactive_vectors --out-dir build/proactive-vectors/a
	./build/gen_proactive_vectors --out-dir build/proactive-vectors/b
	for f in build/proactive-vectors/a/*; do \
	  cmp "$$f" "build/proactive-vectors/b/$$(basename $$f)"; done
	./build/gen_proactive_vectors --check build/proactive-vectors/a
	ASAN_OPTIONS=detect_leaks=0 ./build/gen_proactive_vectors_asan \
	    --out-dir build/proactive-vectors/asan
	for f in build/proactive-vectors/a/*; do \
	  cmp "$$f" "build/proactive-vectors/asan/$$(basename $$f)"; done
	./build/gen_proactive_vectors --heldout build/proactive-vectors/heldout
	./build/test_proactive_trace_parity
	@command -v iverilog >/dev/null 2>&1 || { echo "rtl-check: iverilog not installed (required)" >&2; exit 2; }
	@command -v yosys >/dev/null 2>&1 || { echo "rtl-check: yosys not installed (required)" >&2; exit 2; }
	iverilog -g2005 -DA2FPGA_SIM -o build/proactive.vvp $(PRO_RTL) $(PRO_TB)
	vvp build/proactive.vvp > build/proactive-rtl.log 2>&1
	grep -q "proactive-rtl: PASS" build/proactive-rtl.log
	tail -2 build/proactive-rtl.log
	iverilog -g2005 -DA2FPGA_SIM -o build/proactive-seq.vvp $(PRO_RTL) \
	  rtl/tb_a2fpga_proactive_seq.v
	vvp build/proactive-seq.vvp > build/proactive-seq-rtl.log 2>&1
	grep -q "proactive-seq-rtl: PASS" build/proactive-seq-rtl.log
	tail -2 build/proactive-seq-rtl.log
	iverilog -g2005 -DA2FPGA_SIM -o build/proactive-line-index.vvp $(PRO_RTL) \
	  rtl/tb_a2fpga_proactive_line_index.v
	vvp build/proactive-line-index.vvp > build/proactive-line-index-rtl.log 2>&1
	grep -q "proactive-line-index-rtl: PASS" build/proactive-line-index-rtl.log
	tail -2 build/proactive-line-index-rtl.log
	$(MAKE) --no-print-directory chain-check
	@if [ -x $(MOS_MAUX) ] && [ -x $(PRO_LLD) ] && \
	   [ -f $(PRO_LLVM)/mos-platform/common/lib/libinit-stack.a ]; then \
	  $(MAKE) --no-print-directory chained-workload-check; \
	else \
	  echo "rtl-check: 65C02 toolchain not present -- chained workload eval SKIPPED"; \
	fi
	iverilog -g2005 -o build/proactive-tput.vvp $(PRO_RTL) \
	  rtl/tb_a2fpga_proactive_tput.v
	vvp build/proactive-tput.vvp > build/proactive-tput.log 2>&1
	grep -q "proactive-tput: PASS" build/proactive-tput.log
	grep -E "tput: req=" build/proactive-tput.log
	@if command -v verilator >/dev/null 2>&1; then \
	  verilator --lint-only -Wall $(PRO_RTL) && echo "rtl-check: verilator lint OK ($(PRO_RTL))"; \
	else echo "rtl-check: optional verilator lint not run (verilator absent)"; fi
	yosys -p "read_verilog $(PRO_RTL); synth -top a2fpga_proactive; stat" > build/proactive-synth.log 2>&1
	tail -4 build/proactive-synth.log
	iverilog -g2001 -o build/rtl-vectors/tb.vvp rtl/a2fpga_regs.v rtl/tb_a2fpga_regs.v
	sh test/run_rtl_tb.sh build/rtl-vectors/tb-regs.log 'tb_a2fpga_regs: PASS' -- vvp build/rtl-vectors/tb.vvp
	iverilog -g2001 -o build/rtl-vectors/tb_tap.vvp rtl/a2fpga_passive_tap.v rtl/tb_a2fpga_passive_tap.v
	sh test/run_rtl_tb.sh build/rtl-vectors/tb-tap.log 'tb_a2fpga_passive_tap: PASS' -- vvp build/rtl-vectors/tb_tap.vvp
	iverilog -g2001 -DA2FPGA_SIM -o build/rtl-vectors/tb_flight_recorder.vvp rtl/a2fpga_passive_tap.v $(FLIGHT_RTL) rtl/tb_a2fpga_flight_recorder.v
	sh test/run_rtl_tb.sh build/rtl-vectors/tb-flight-recorder.log 'tb_a2fpga_flight_recorder: PASS' -- vvp build/rtl-vectors/tb_flight_recorder.vvp
	iverilog -g2001 -o build/rtl-vectors/tb_mmio.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/tb_a2fpga_tap_mmio.v
	sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio.vvp +VECTORS=build/rtl-vectors/mmio1.txt
	iverilog -g2001 -DE2E_RING_AW6 -o build/rtl-vectors/tb_mmio_e2e.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/tb_a2fpga_tap_mmio.v
	sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio-e2e-io.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio_e2e.vvp +VECTORS=build/rtl-vectors/e2e-io1.txt
	sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio-e2e-slot.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio_e2e.vvp +VECTORS=build/rtl-vectors/e2e-slot1.txt
	sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio-a21891.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio_e2e.vvp +VECTORS=$(PARITY_VEC)
	iverilog -g2001 -DE2E_RING_AW3 -o build/rtl-vectors/tb_mmio_ovf.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/tb_a2fpga_tap_mmio.v
	sh test/run_rtl_tb.sh build/rtl-vectors/tb-mmio-a21896-ovf.log 'tb_a2fpga_tap_mmio: PASS' -- vvp build/rtl-vectors/tb_mmio_ovf.vvp +VECTORS=$(PARITY_OVF_VEC)
	@if command -v iverilog >/dev/null 2>&1; then \
	  iverilog -g2005 -o build/coproc.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v rtl/a2fpga_raster.v rtl/a2fpga_coproc_top.v rtl/tb_a2fpga_coproc_top.v && \
	  vvp build/coproc.vvp | tee build/coproc-rtl.log | grep -q "coproc-top: PASS" && \
	  python3 -I -B test/check-coproc-invariants.py; \
	else echo "rtl-check: iverilog not installed -- unified coproc cosim SKIPPED"; fi
	@if [ -x $(MOS_MAUX) ]; then \
	  $(MOS_MAUX) -Oz -Iinclude -c $(SDK_SRC) -o build/rtl-vectors/a2fpga_sdk_65c02.o && \
	  $(MOS_MAUX) -Oz -Iinclude -c $(GUEST_SRC) -o build/rtl-vectors/a2fpga_tap_guest_65c02.o && \
	  $(MOS_MAUX) -Oz -Iinclude -c $(MMIO_SRC) -o build/rtl-vectors/a2fpga_tap_mmio_65c02.o && \
	  $(MOS_MAUX) -Oz -Iinclude -c $(TAPCTL_SRC) -o build/rtl-vectors/a2tapctl_65c02.o && \
	  $(MOS_MAUX) -Oz -DA2TAPCTL_TARGET -Iinclude -c $(TAPCTL_SRC) -o build/rtl-vectors/a2tapctl_target_65c02.o && \
	  $(MOS_MAUX) -Oz -Iinclude -c $(PRO_SDK_SRC) -o build/rtl-vectors/a2fpga_proactive_sdk_65c02.o && \
	  $(MOS_MAUX) -Oz -Iinclude -c $(PRO_FS_SRC) -o build/rtl-vectors/a2fpga_proactive_fs_65c02.o && \
	  echo "rtl-check: SDK + tap guest/MMIO + a2tapctl + proactive SDK/FS 65C02 compile OK"; \
	else \
	  echo "rtl-check: 65C02 toolchain not present -- SDK portability compile skipped"; \
	fi
	@if [ -x $(MOS_MAUX) ] && [ -x $(PRO_LLD) ] && \
	   [ -f $(PRO_LLVM)/mos-platform/common/lib/libinit-stack.a ]; then \
	  $(MAKE) --no-print-directory sdk-emu; \
	  $(MAKE) --no-print-directory fs-snoop-check; \
	  $(MAKE) --no-print-directory wc-crc-check; \
	else \
	  echo "rtl-check: 65C02 toolchain not present -- SDK guest-image execution SKIPPED"; \
	fi

# Matched A/B cycle benchmark (vrEmu6502 vs the bulkio model), run twice
# for reproducibility and under ASan/UBSan; cross-checks a2emu65 when the
# tool is on PATH.
bench: build/bench_bulkio build/bench_bulkio_asan build/bench_reducer \
       build/bench_reducer_asan build/bench_proactive \
       build/bench_proactive_asan
	sh test/run_bulkio_bench.sh ./build/bench_bulkio ./build/bench_bulkio_asan $(A2EMU65)
	sh test/run_reducer_bench.sh ./build/bench_reducer ./build/bench_reducer_asan $(A2EMU65)
	sh test/run_proactive_bench.sh ./build/bench_proactive ./build/bench_proactive_asan $(A2EMU65)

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

# A2-1868: bare-metal 65C02 SDK guest image (flat $3000) + vrEmu6502
# runner.  Needs the pinned LLVM-MOS; rtl-check guards on it.
# A2-3689: function/data sections let --gc-sections drop SDK entry points
# the guest images do not call, keeping the flat image under the soft
# stack with the GH19 layout margin after adding ARM_CONTINUE/TOTAL.
PRO_GC_CFLAGS := -ffunction-sections -fdata-sections
PRO_GC_LDFLAGS := --gc-sections
build/proactive_sdk_guest.o: $(PRO_SDK_GUEST) $(PRO_SDK_HDR) $(PRO_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) -Iinclude -c -o $@ $(PRO_SDK_GUEST)

build/proactive_sdk_sdk.o: $(PRO_SDK_SRC) $(PRO_SDK_HDR) $(PRO_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) -Iinclude -c -o $@ $(PRO_SDK_SRC)

build/proactive_sdk_guest_trace.o: $(PRO_TRACE_GUEST) $(PRO_SDK_HDR) \
                                   $(PRO_TRACE_HDR) $(PRO_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) -Iinclude -c -o $@ $(PRO_TRACE_GUEST)

build/proactive_sdk_start.o: $(PRO_SDK_START)
	mkdir -p build
	$(MOS_MAUX) -c -o $@ $(PRO_SDK_START)

build/proactive_sdk_rt.o: $(PRO_SDK_RT)
	mkdir -p build
	$(MOS_MAUX) -c -o $@ $(PRO_SDK_RT)

build/proactive-sdk-guest.bin: build/proactive_sdk_guest.o build/proactive_sdk_sdk.o \
                               build/proactive_sdk_start.o build/proactive_sdk_rt.o
	$(PRO_LLD) $(PRO_GC_LDFLAGS) --image-base=0 -Ttext=0x1000 --defsym=__stack=0x2FEF \
	    $(PRO_RC_DEFS) -o build/proactive-sdk-guest.elf \
	    build/proactive_sdk_start.o build/proactive_sdk_guest.o \
	    build/proactive_sdk_sdk.o build/proactive_sdk_rt.o $(PRO_RT_LIBS)
	python3 test/extract_flat_elf.py build/proactive-sdk-guest.elf \
	    --vaddr 0x1000 --out $@

# A2-1893: parity image -- replays the held-out tape through the same SDK
# objects (rides the same indexed-address decode path as a2emu65).
build/proactive-sdk-guest-trace.bin: build/proactive_sdk_guest_trace.o \
                                     build/proactive_sdk_sdk.o \
                                     build/proactive_sdk_start.o \
                                     build/proactive_sdk_rt.o \
                                     build/proactive-vectors/heldout/exp_crc.hex
	$(PRO_LLD) $(PRO_GC_LDFLAGS) --image-base=0 -Ttext=0x1000 --defsym=__stack=0x2FEF \
	    $(PRO_RC_DEFS) -o build/proactive-sdk-guest-trace.elf \
	    build/proactive_sdk_start.o build/proactive_sdk_guest_trace.o \
	    build/proactive_sdk_sdk.o build/proactive_sdk_rt.o $(PRO_RT_LIBS)
	python3 test/extract_flat_elf.py build/proactive-sdk-guest-trace.elf \
	    --vaddr 0x1000 --out $@

# A2-3771: sequential FS-read chain guest (8 x 512 B) for the
# transport-overhead A/B.  Two SDK objects are built from the same
# source: portable (a2f_sdk_io_t callbacks) and direct MMIO.
build/proactive_chain_guest.o: test/proactive_chain_guest.c $(PRO_SDK_HDR) $(PRO_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) -Iinclude -c -o $@ test/proactive_chain_guest.c

build/proactive_chain_sdk_portable.o: $(PRO_SDK_SRC) $(PRO_SDK_HDR) $(PRO_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) -Iinclude -c -o $@ $(PRO_SDK_SRC)

build/proactive_chain_sdk_direct.o: $(PRO_SDK_SRC) $(PRO_SDK_HDR) $(PRO_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) -DA2FPGA_SDK_DIRECT_MMIO -Iinclude -c -o $@ $(PRO_SDK_SRC)

build/proactive-chain-guest-portable.bin: build/proactive_chain_guest.o \
                                         build/proactive_chain_sdk_portable.o \
                                         build/proactive_sdk_start.o \
                                         build/proactive_sdk_rt.o
	$(PRO_LLD) $(PRO_GC_LDFLAGS) --image-base=0 -Ttext=0x1000 --defsym=__stack=0x2FEF \
	    $(PRO_RC_DEFS) -o build/proactive-chain-guest-portable.elf \
	    build/proactive_sdk_start.o build/proactive_chain_guest.o \
	    build/proactive_chain_sdk_portable.o build/proactive_sdk_rt.o $(PRO_RT_LIBS)
	python3 test/extract_flat_elf.py build/proactive-chain-guest-portable.elf \
	    --vaddr 0x1000 --out $@

build/proactive-chain-guest-direct.bin: build/proactive_chain_guest.o \
                                       build/proactive_chain_sdk_direct.o \
                                       build/proactive_sdk_start.o \
                                       build/proactive_sdk_rt.o
	$(PRO_LLD) $(PRO_GC_LDFLAGS) --image-base=0 -Ttext=0x1000 --defsym=__stack=0x2FEF \
	    $(PRO_RC_DEFS) -o build/proactive-chain-guest-direct.elf \
	    build/proactive_sdk_start.o build/proactive_chain_guest.o \
	    build/proactive_chain_sdk_direct.o build/proactive_sdk_rt.o $(PRO_RT_LIBS)
	python3 test/extract_flat_elf.py build/proactive-chain-guest-direct.elf \
	    --vaddr 0x1000 --out $@

build/test_proactive_sdk_emu: $(PRO_SDK_EMU) $(PRO_CASES) $(HARNESS_HDR) \
                              $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) \
                              build/vrEmu6502.o $(RDC_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -Wno-unused-function -Itest -I$(VENDOR_DIR) -o $@ \
	    $(PRO_SDK_EMU) $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) build/vrEmu6502.o

.PHONY: sdk-emu fs-snoop-check
sdk-emu: build/proactive-sdk-guest.bin build/proactive-sdk-guest-trace.bin \
         build/test_proactive_sdk_emu
	sh $(PRO_SDK_SCRIPT) ./build/test_proactive_sdk_emu \
	    build/proactive-sdk-guest.bin build/proactive-sdk-guest-trace.bin

# A2-3771: host + EMU chain benchmark (portable callbacks vs direct
# MMIO).  Both images must produce the same digest and TOTAL; the
# direct image is compared by cycle count.
fs-snoop-check: build/test_proactive_fs \
                build/proactive-chain-guest-portable.bin \
                build/proactive-chain-guest-direct.bin \
                build/test_proactive_sdk_emu
	./build/test_proactive_fs
	./build/test_proactive_sdk_emu build/proactive-chain-guest-portable.bin chain
	./build/test_proactive_sdk_emu build/proactive-chain-guest-direct.bin chain
	python3 test/check_gh19_layout.py \
	    build/proactive-chain-guest-portable.elf \
	    build/proactive-chain-guest-portable.bin --load 0x1000 \
	    --window-base 0x4000 --window-len 0x400
	python3 test/check_gh19_layout.py \
	    build/proactive-chain-guest-direct.elf \
	    build/proactive-chain-guest-direct.bin --load 0x1000 \
	    --window-base 0x4000 --window-len 0x400

# A2-3786 production guest image + EMU runner + wc/crc check/bench.
build/wc_crc_guest.o: $(PRO_WC_GUEST) $(PRO_FS_HDR) $(PRO_SDK_HDR) $(PRO_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) \
	    -Iinclude -c -o $@ $(PRO_WC_GUEST)

build/proactive_fs_direct.o: $(PRO_FS_SRC) $(PRO_FS_HDR) $(PRO_SDK_HDR) $(PRO_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) \
	    -DA2FPGA_SDK_DIRECT_MMIO -Iinclude -c -o $@ $(PRO_FS_SRC)

build/wc-crc-guest.bin: build/wc_crc_guest.o build/proactive_fs_direct.o \
                        build/proactive_chain_sdk_direct.o \
                        build/proactive_sdk_start.o build/proactive_sdk_rt.o
	$(PRO_LLD) $(PRO_GC_LDFLAGS) --image-base=0 -Ttext=0x1000 \
	    --defsym=__stack=0x3FEF $(PRO_RC_DEFS) \
	    -o build/wc-crc-guest.elf build/proactive_sdk_start.o \
	    build/wc_crc_guest.o build/proactive_fs_direct.o \
	    build/proactive_chain_sdk_direct.o build/proactive_sdk_rt.o \
	    $(PRO_RT_LIBS)
	python3 test/extract_flat_elf.py build/wc-crc-guest.elf \
	    --vaddr 0x1000 --out $@

build/test_wc_crc_emu: $(PRO_WC_EMU) $(PRO_CASES) $(RDC_CASES) \
                       $(HARNESS_HDR) $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) \
                       $(PRO_HDR) $(RDC_HDR) $(CARD_HDR) build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) -Wno-unused-function -Itest -I$(VENDOR_DIR) -o $@ \
	    $(PRO_WC_EMU) $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) build/vrEmu6502.o

wc-crc-check: build/test_proactive_wc_crc build/wc-crc-guest.bin \
              build/test_wc_crc_emu
	./build/test_proactive_wc_crc
	python3 test/check_gh19_layout.py build/wc-crc-guest.elf \
	    build/wc-crc-guest.bin --load 0x1000 \
	    --window-base 0x4000 --window-len 0x400
	./build/test_wc_crc_emu build/wc-crc-guest.bin hw 2 37
	./build/test_wc_crc_emu build/wc-crc-guest.bin sw 2 37
	./build/test_wc_crc_emu build/wc-crc-guest.bin absent 2 37
	./build/test_wc_crc_emu build/wc-crc-guest.bin irq 2 37
	./build/test_wc_crc_emu build/wc-crc-guest.bin irq-bad 1 0
	./build/test_wc_crc_emu build/wc-crc-guest.bin hw 32 63
	./build/test_wc_crc_emu build/wc-crc-guest.bin native 2 37
	python3 -I -B $(PRO_WC_REPORT) --emu ./build/test_wc_crc_emu \
	    --image build/wc-crc-guest.bin

# A2-1897: GH19 Phase-6 closeout chain -- HOST SDK parity, EMU guest
# trace parity, RTL held-out tb, Fmax/fit gates, size/stack gates and the
# three-way digest (see test/run_gh19_closeout.sh).  Deterministic: two
# runs print identical gate lines and the same digest.
.PHONY: gh19-closeout
gh19-closeout: build/test_proactive_trace_parity build/test_proactive_sdk_emu \
               build/proactive-sdk-guest.bin build/proactive-sdk-guest-trace.bin
	sh test/run_gh19_closeout.sh

# A2-1874: Gowin GW2AR-18 synthesis-prep fit (yosys synth_gowin).  This is
# SYNTH-prep generic-primitive mapping only -- not placed-and-routed
# PHYSICAL evidence.  Budget reference: A2-1862 A2N20v2 classic free
# 12,176 LUT / 11,523 FF / 6 BSRAM blocks.
synth-gowin:
	mkdir -p build
	@if command -v yosys >/dev/null 2>&1; then \
	  yosys -Q -p "read_verilog $(PRO_RTL); synth_gowin -top a2fpga_proactive" \
	    > build/a2fpga_proactive_gowin.log 2>&1 || { \
	      echo "synth-gowin: yosys failed (see build/a2fpga_proactive_gowin.log)"; exit 1; }; \
	  python3 test/check-gowin-fit.py build/a2fpga_proactive_gowin.log; \
	else echo "synth-gowin: yosys not installed -- SYNTH-prep SKIPPED"; fi
	@echo "synth-gowin timing: NON-DEPLOYABLE-PROBE (standalone LFSR probe proactive_pnr_top; not full-card a2fpga_core timing; never flash)"
	@if [ -n "$(NEXTPNR)" ]; then \
	  mkdir -p build/synth && \
	  yosys -Q -p "read_verilog $(PRO_RTL) rtl/proactive_pnr_top.v; hierarchy -top proactive_pnr_top; synth_gowin -family gw2a -top proactive_pnr_top -json build/synth/proactive_pnr_top.json" >/dev/null 2>&1 && \
	  $(NEXTPNR) --device GW2A-LV18QN88C8/I7 --vopt family=GW2A-18C --vopt cst=rtl/proactive_pnr_top.cst \
	    --json build/synth/proactive_pnr_top.json --freq 54 \
	    --timing-allow-fail --seed 1 --report build/synth/proactive_pnr-report.json \
	    > build/a2fpga_proactive_timing.log 2>&1; \
	  python3 test/check-gowin-timing.py build/a2fpga_proactive_timing.log; \
	else python3 test/check-gowin-timing.py --skip "nextpnr-himbaechel-gowin absent; yosys sta needs a liberty file"; fi
	@if [ -n "$(NEXTPNR)" ]; then \
	  grep -E "Max frequency" build/a2fpga_proactive_timing.log | head -5; \
	else echo "timing-gowin: no place-and-route timing tool installed -- Fmax SKIPPED (SYNTH-prep only)"; fi

build/gen_proactive_vectors: $(PRO_VEC_GEN) $(PRO_SRC) $(PRO_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_VEC_GEN) $(PRO_SRC)

build/gen_proactive_vectors_asan: $(PRO_VEC_GEN) $(PRO_SRC) $(PRO_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_VEC_GEN) $(PRO_SRC)

build/test_proactive: $(PRO_SRC) $(PRO_TEST) $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_SRC) $(PRO_TEST)

build/test_proactive_seq: $(PRO_SRC) test/test_a2fpga_proactive_seq.c \
                           $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_SRC) test/test_a2fpga_proactive_seq.c

build/test_proactive_multired: $(PRO_SRC) test/test_a2fpga_proactive_multired.c \
                           $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_SRC) test/test_a2fpga_proactive_multired.c

build/test_proactive_chain: $(PRO_SRC) test/test_a2fpga_proactive_chain.c \
                           $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_SRC) test/test_a2fpga_proactive_chain.c

build/test_proactive_chain_asan: $(PRO_SRC) test/test_a2fpga_proactive_chain.c \
                                 $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_SRC) test/test_a2fpga_proactive_chain.c

# A2-3703 matched 512 B-block workload suite (C model + portable SDK)
build/test_chained_workload: $(PRO_SRC) $(PRO_SDK_SRC) $(CHAIN_TEST) \
                             $(PRO_HDR) $(PRO_SDK_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(CHAIN_TEST) $(PRO_SRC) $(PRO_SDK_SRC)

build/test_chained_workload_asan: $(PRO_SRC) $(PRO_SDK_SRC) $(CHAIN_TEST) \
                                  $(PRO_HDR) $(PRO_SDK_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(CHAIN_TEST) $(PRO_SRC) $(PRO_SDK_SRC)

build/bench_chained_cpu: $(CHAIN_CPU_BENCH) $(HARNESS_HDR) build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) -Wno-unused-function -Itest -I$(VENDOR_DIR) \
	    -o $@ $(CHAIN_CPU_BENCH) build/vrEmu6502.o

build/chained_workload_guest.o: $(CHAIN_GUEST) $(PRO_HDR) $(PRO_SDK_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -fno-lto -ffreestanding -nostdlib $(PRO_GC_CFLAGS) \
	    -Iinclude -c -o $@ $(CHAIN_GUEST)

build/chained-workload-guest.bin: build/chained_workload_guest.o \
                                  build/proactive_sdk_sdk.o \
                                  build/proactive_sdk_start.o \
                                  build/proactive_sdk_rt.o
	$(PRO_LLD) $(PRO_GC_LDFLAGS) --image-base=0 -Ttext=0x1000 \
	    --defsym=__stack=0x3FEF $(PRO_RC_DEFS) \
	    -o build/chained-workload-guest.elf \
	    build/proactive_sdk_start.o build/chained_workload_guest.o \
	    build/proactive_sdk_sdk.o build/proactive_sdk_rt.o $(PRO_RT_LIBS)
	python3 test/extract_flat_elf.py build/chained-workload-guest.elf \
	    --vaddr 0x1000 --out $@
	python3 test/check_gh19_layout.py build/chained-workload-guest.elf $@ \
	    --load 0x1000 --window-base 0x4000 --window-len 0x200 --margin 0x100

build/test_chained_workload_emu: $(CHAIN_EMU) $(PRO_CASES) $(RDC_CASES) \
                                 $(HARNESS_HDR) $(PRO_SRC) $(RDC_SRC) \
                                 $(TRACE_SRC) $(PRO_SDK_HDR) $(PRO_HDR) \
                                 $(CARD_HDR) build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) -Wno-unused-function -Itest -I$(VENDOR_DIR) -o $@ \
	    $(CHAIN_EMU) $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) build/vrEmu6502.o

# A2-3703 full matched workload gate: C model + EMU hand baseline + EMU
# SDK guest + iverilog RTL cosim + deterministic 4-way cycle/overhead
# report.  Requires the pinned LLVM-MOS + iverilog; rtl-check guards it.
chained-workload-check: build/test_chained_workload build/bench_chained_cpu \
                        build/chained-workload-guest.bin \
                        build/test_chained_workload_emu
	./build/test_chained_workload
	./build/bench_chained_cpu
	@command -v iverilog >/dev/null 2>&1 || { echo "chained-workload-check: iverilog not installed (required)" >&2; exit 2; }
	./build/test_chained_workload_emu build/chained-workload-guest.bin > build/chained-workload-emu.log 2>&1
	grep -q "chained-workload-emu: PASS" build/chained-workload-emu.log
	tail -3 build/chained-workload-emu.log
	iverilog -g2005 -DA2FPGA_SIM -o build/chained-workload.vvp $(PRO_RTL) $(CHAIN_RTL_TB)
	vvp build/chained-workload.vvp > build/chained-workload-rtl.log 2>&1
	grep -q "chained-workload-rtl: PASS" build/chained-workload-rtl.log
	cat build/chained-workload-rtl.log
	python3 -I -B $(CHAIN_REPORT) --rtl-log build/chained-workload-rtl.log

# A2-3689 RTL chained continuation bench (positive + fail-closed negatives)
chain-check:
	mkdir -p build
	@if command -v iverilog >/dev/null 2>&1; then \
	  iverilog -g2005 -DA2FPGA_SIM -o build/proactive-chain.vvp $(PRO_RTL) \
	    rtl/tb_a2fpga_proactive_chain.v && \
	  vvp build/proactive-chain.vvp > build/proactive-chain.log 2>&1 && \
	  grep -q "proactive-chain-rtl: PASS" build/proactive-chain.log && \
	  tail -2 build/proactive-chain.log; \
	else echo "chain-check: iverilog not installed -- SKIPPED"; fi

# A2-3586 RTL multi-reducer bench (positive + hole/overwrite negatives)
multired-check:
	mkdir -p build
	@if command -v iverilog >/dev/null 2>&1; then \
	  iverilog -g2005 -DA2FPGA_SIM -o build/proactive-multired.vvp $(PRO_RTL) \
	    rtl/tb_a2fpga_proactive_multired.v && \
	  vvp build/proactive-multired.vvp | tee build/proactive-multired.log | grep -q "proactive-multired-rtl: PASS"; \
	else echo "multired-check: iverilog not installed -- SKIPPED"; fi

build/test_proactive_seq_asan: $(PRO_SRC) test/test_a2fpga_proactive_seq.c \
                               $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_SRC) test/test_a2fpga_proactive_seq.c

build/test_proactive_sdk: $(PRO_SDK_TEST) $(PRO_SDK_SRC) $(PRO_SRC) \
                          $(PRO_SDK_HDR) $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_SDK_TEST) $(PRO_SDK_SRC) $(PRO_SRC)

build/test_proactive_sdk_asan: $(PRO_SDK_TEST) $(PRO_SDK_SRC) $(PRO_SRC) \
                               $(PRO_SDK_HDR) $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_SDK_TEST) $(PRO_SDK_SRC) $(PRO_SRC)

# A2-3771: sequential FS read-buffer snoop session prototype + transport
# callback accounting against the executable card model.
build/test_proactive_fs: $(PRO_FS_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC) \
                          $(PRO_FS_HDR) $(PRO_SDK_HDR) $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_FS_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC)

build/test_proactive_fs_asan: $(PRO_FS_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) \
                               $(PRO_SRC) $(PRO_FS_HDR) $(PRO_SDK_HDR) \
                               $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_FS_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC)

# A2-3786 production wc -l + CRC-32 host suite (guarded readback,
# ownership/generation/bank coherence, IRQ guard, SW fallback).
build/test_proactive_wc_crc: $(PRO_WC_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) \
                              $(PRO_SRC) $(PRO_FS_HDR) $(PRO_SDK_HDR) \
                              $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_WC_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC)

build/test_proactive_wc_crc_asan: $(PRO_WC_TEST) $(PRO_FS_SRC) \
                                  $(PRO_SDK_SRC) $(PRO_SRC) $(PRO_FS_HDR) \
                                  $(PRO_SDK_HDR) $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_WC_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC)

# gh#52 bounded speculative newline-offset index (model + SDK + FS + RTL)
build/test_proactive_line_index: $(PRO_LINE_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) \
                                 $(PRO_SRC) $(PRO_FS_HDR) $(PRO_SDK_HDR) \
                                 $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_LINE_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC)

build/test_proactive_line_index_asan: $(PRO_LINE_TEST) $(PRO_FS_SRC) \
                                       $(PRO_SDK_SRC) $(PRO_SRC) $(PRO_FS_HDR) \
                                       $(PRO_SDK_HDR) $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_LINE_TEST) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC)

build/bench_line_index: $(PRO_LINE_BENCH) $(PRO_FS_SRC) $(PRO_SDK_SRC) \
                        $(PRO_SRC) $(PRO_FS_HDR) $(PRO_SDK_HDR) \
                        $(PRO_HDR) $(CARD_HDR) build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) -Wno-unused-function -Itest -I$(VENDOR_DIR) \
	    -o $@ $(PRO_LINE_BENCH) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC) \
	    build/vrEmu6502.o

build/bench_line_index_asan: $(PRO_LINE_BENCH) $(PRO_FS_SRC) $(PRO_SDK_SRC) \
                             $(PRO_SRC) $(PRO_FS_HDR) $(PRO_SDK_HDR) \
                             $(PRO_HDR) $(CARD_HDR) build/vrEmu6502_asan.o
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -Wno-unused-function -Itest -I$(VENDOR_DIR) \
	    -o $@ $(PRO_LINE_BENCH) $(PRO_FS_SRC) $(PRO_SDK_SRC) $(PRO_SRC) \
	    build/vrEmu6502_asan.o

# A2-1889: HOST parity of the SDK decode path against the held-out tape.
build/proactive-vectors/heldout/exp_crc.hex: build/gen_proactive_vectors
	mkdir -p build/proactive-vectors/heldout
	./build/gen_proactive_vectors --heldout build/proactive-vectors/heldout

build/test_proactive_trace_parity: $(PRO_TRACE_TEST) \
                                   build/proactive-vectors/heldout/exp_crc.hex \
                                   $(PRO_SDK_SRC) $(PRO_SRC) $(PRO_SDK_HDR) \
                                   $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(PRO_TRACE_TEST) $(PRO_SDK_SRC) $(PRO_SRC)

build/test_proactive_trace_parity_asan: $(PRO_TRACE_TEST) \
                                        build/proactive-vectors/heldout/exp_crc.hex \
                                        $(PRO_SDK_SRC) $(PRO_SRC) $(PRO_SDK_HDR) \
                                        $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_TRACE_TEST) $(PRO_SDK_SRC) $(PRO_SRC)

build/test_proactive_asan: $(PRO_SRC) $(PRO_TEST) $(PRO_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(PRO_SRC) $(PRO_TEST)

# The proactive 3-way bench links the reducer engine for the offload
# column and the trace/replay core for a2f_crc32, but no bulkio engine.
build/bench_proactive: $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) $(PRO_BENCH) \
                       $(PRO_CASES) $(HARNESS_HDR) build/vrEmu6502.o \
                       $(PRO_HDR) $(RDC_HDR) $(CARD_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -Wno-unused-function -Itest -I$(VENDOR_DIR) -o $@ \
	    $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) $(PRO_BENCH) build/vrEmu6502.o

build/bench_proactive_asan: $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) $(PRO_BENCH) \
                            $(PRO_CASES) $(HARNESS_HDR) \
                            build/vrEmu6502_asan.o $(PRO_HDR) $(RDC_HDR) \
                            $(CARD_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -Wno-unused-function -Itest -I$(VENDOR_DIR) -o $@ \
	    $(PRO_SRC) $(RDC_SRC) $(TRACE_SRC) $(PRO_BENCH) \
	    build/vrEmu6502_asan.o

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

build/test_a2fpga_coproc_window: $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                                $(PRO_SRC) $(PRO_SDK_SRC) \
                                test/test_a2fpga_coproc_window.c \
                                $(MMIO_HDR) $(GUEST_HDR) $(TAP_HDR) $(PRO_HDR) $(PRO_SDK_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -Iinclude -o $@ $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) \
	    $(TRACE_SRC) $(PRO_SRC) $(PRO_SDK_SRC) test/test_a2fpga_coproc_window.c

build/test_a2fpga_coproc_window_asan: $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) $(TRACE_SRC) \
                                     $(PRO_SRC) $(PRO_SDK_SRC) \
                                     test/test_a2fpga_coproc_window.c \
                                     $(MMIO_HDR) $(GUEST_HDR) $(TAP_HDR) $(PRO_HDR) $(PRO_SDK_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -Iinclude -o $@ $(MMIO_SRC) $(GUEST_SRC) $(TAP_SRC) \
	    $(TRACE_SRC) $(PRO_SRC) $(PRO_SDK_SRC) test/test_a2fpga_coproc_window.c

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

build/a2trace: $(SRC) $(FLIGHT_SRC) $(TAP_SRC) $(CLI_SRC) $(HDRS) $(FLIGHT_HDR) $(TAP_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(FLIGHT_SRC) $(TAP_SRC) $(CLI_SRC)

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

build/a2trace_asan: $(SRC) $(FLIGHT_SRC) $(TAP_SRC) $(CLI_SRC) $(HDRS) $(FLIGHT_HDR) $(TAP_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(FLIGHT_SRC) $(TAP_SRC) $(CLI_SRC)

build/test_flight_recorder: $(FLIGHT_SRC) $(FLIGHT_HDR) $(TAP_SRC) $(TAP_HDR) \
                            $(TRACE_SRC) $(FLIGHT_TEST)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(FLIGHT_SRC) $(TAP_SRC) $(TRACE_SRC) $(FLIGHT_TEST)

build/test_flight_recorder_asan: $(FLIGHT_SRC) $(FLIGHT_HDR) $(TAP_SRC) \
                                  $(TAP_HDR) $(TRACE_SRC) $(FLIGHT_TEST)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(FLIGHT_SRC) $(TAP_SRC) $(TRACE_SRC) \
	    $(FLIGHT_TEST)

clean:
	rm -rf build

# A2-4116/A2-4210 (GitHub #69) Slot-4 wireframe rasterizer Config 2
# (NON-DEPLOYABLE, simulation first): C reference (plain + ASan/UBSan)
# generates the command program + 280x192 golden frames, iverilog runs
# rtl/tb_a2fpga_raster.v (Config 2 default + legacy 128x120 parameter check),
# and every pixel of every dumped frame is compared; verilator lint; PPM.
RASTER_RTL := rtl/a2fpga_raster.v
RASTER_TB  := rtl/tb_a2fpga_raster.v
RASTER_REF := test/raster_ref.c
raster-check: $(RASTER_RTL) $(RASTER_TB) $(RASTER_REF)
	@command -v iverilog >/dev/null 2>&1 || { echo "raster-check: iverilog not installed (required)" >&2; exit 2; }
	mkdir -p build/raster
	$(CC) $(CFLAGS) -Wno-unused-function -o build/raster/raster_ref $(RASTER_REF)
	$(CC) $(ASAN_CFLAGS) -Wno-unused-function -o build/raster/raster_ref_asan $(RASTER_REF)
	./build/raster/raster_ref_asan gen build/raster/prog_asan.hex build/raster/ref_asan.txt
	./build/raster/raster_ref gen build/raster/prog.hex build/raster/ref.txt
	cmp build/raster/prog.hex build/raster/prog_asan.hex
	cmp build/raster/ref.txt build/raster/ref_asan.txt
	iverilog -g2005 -o build/raster/tb.vvp $(RASTER_RTL) $(RASTER_TB)
	vvp -n build/raster/tb.vvp +prog=build/raster/prog.hex +dump=build/raster/rtl.txt | tee build/raster/tb.log | grep -v WARNING
	grep -q "TB_RASTER PASS" build/raster/tb.log
	./build/raster/raster_ref_asan cmp build/raster/ref.txt build/raster/rtl.txt build/raster/frame
	sha256sum build/raster/frame0.ppm build/raster/frame1.ppm build/raster/frame2.ppm
	@if command -v verilator >/dev/null 2>&1; then \
	  verilator --lint-only -Wall $(RASTER_RTL) && echo "raster-check: verilator lint OK"; \
	else echo "raster-check: optional verilator lint not run (verilator absent)"; fi
	@echo "raster-check: PASS (Config 2 280x192 1-bpp 161,280/161,280 pixels + legacy 128x120 param check)"

# Standalone Yosys GW2A stat gate (A2-4210): Config 2 default (280x192,
# 36-byte stride, 4x2,048 B bank split) must infer exactly 8 BSRAM / 0 DSP;
# the legacy parameter override (128x120, stride 16, 1 bank/buffer,
# RING_AW=9) must infer exactly 2 BSRAM / 0 DSP.  Standalone counts do NOT
# prove an integrated HDMI + MB4 + tap + rasterizer fit unless combined
# with full-card gw_sh synthesis | timing.
raster-synth: $(RASTER_RTL)
	@command -v yosys >/dev/null 2>&1 || { echo "raster-synth: yosys not installed -- skipped"; exit 0; }
	mkdir -p build/raster
	yosys -p "read_verilog $(RASTER_RTL); synth_gowin -top a2fpga_raster -family gw2a; stat" > build/raster/yosys.log 2>&1
	yosys -p "read_verilog $(RASTER_RTL); chparam -set FB_W 128 -set FB_H 120 -set FB_STRIDE 16 -set FB_BANKS 1 -set RING_AW 9 a2fpga_raster; synth_gowin -top a2fpga_raster -family gw2a; stat" > build/raster/yosys-legacy.log 2>&1
	@echo "raster-synth: Config 2 (280x192, stride 36, 4 banks/buf):"
	@awk '/Printing statistics/{f=1} f' build/raster/yosys.log | grep -E "^ +(Number of cells|ALU|DFF|LUT|MUX2|DPB|SDPB|DPX9B|SDPX9B|MULT|DSP)"
	@echo "raster-synth: legacy params (128x120, stride 16, 1 bank/buf, RING_AW=9):"
	@awk '/Printing statistics/{f=1} f' build/raster/yosys-legacy.log | grep -E "^ +(Number of cells|ALU|DFF|LUT|MUX2|DPB|SDPB|DPX9B|SDPX9B|MULT|DSP)"
	@b=$$(awk '/Printing statistics/{f=1} f && $$1 ~ /^(DPB|SDPB|DPX9B|SDPX9B|SP|SPX9)$$/ {n+=$$2} END{print n+0}' build/raster/yosys.log); \
	 d=$$(awk '/Printing statistics/{f=1} f && $$1 ~ /^(MULT|MULTALU|MULTADDALU|ALU54D|PADD)/ {n+=$$2} END{print n+0}' build/raster/yosys.log); \
	 lb=$$(awk '/Printing statistics/{f=1} f && $$1 ~ /^(DPB|SDPB|DPX9B|SDPX9B|SP|SPX9)$$/ {n+=$$2} END{print n+0}' build/raster/yosys-legacy.log); \
	 ld=$$(awk '/Printing statistics/{f=1} f && $$1 ~ /^(MULT|MULTALU|MULTADDALU|ALU54D|PADD)/ {n+=$$2} END{print n+0}' build/raster/yosys-legacy.log); \
	 echo "raster-synth: config2 bsram=$$b dsp=$$d legacy bsram=$$lb dsp=$$ld (standalone; not an integrated-fit proof)"; \
	 test "$$b" -eq 8 && test "$$d" -eq 0 && test "$$lb" -eq 2 && test "$$ld" -eq 0

# A2-4138/A2-4210 (GitHub #69 Slice 2) integrated Bank-2 rasterizer
# testbench: runs the exact raster_ref 3-frame / 161,280-pixel Config 2
# (280x192) program through the unified coproc top via bank-select writes
# (0xCF <- 0x02), verifying Bank-2 decode, Discovery v2, 9-bit X and
# scanout are bit-exact in the integrated wrapper.
coproc-bank2-check: $(RASTER_RTL) $(RASTER_REF) rtl/a2fpga_coproc_top.v rtl/tb_a2fpga_coproc_bank2.v
	@command -v iverilog >/dev/null 2>&1 || { echo "coproc-bank2-check: iverilog not installed (required)" >&2; exit 2; }
	mkdir -p build/raster
	$(CC) $(CFLAGS) -Wno-unused-function -o build/raster/raster_ref $(RASTER_REF)
	./build/raster/raster_ref gen build/raster/coproc_prog.hex build/raster/coproc_ref.txt
	iverilog -g2005 -o build/raster/coproc_bank2.vvp rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v $(RASTER_RTL) rtl/a2fpga_coproc_top.v rtl/tb_a2fpga_coproc_bank2.v
	vvp -n build/raster/coproc_bank2.vvp +prog=build/raster/coproc_prog.hex +dump=build/raster/coproc_rtl.txt | tee build/raster/coproc_bank2.log | grep -v WARNING
	grep -q "TB_COPROC_BANK2 PASS" build/raster/coproc_bank2.log
	./build/raster/raster_ref cmp build/raster/coproc_ref.txt build/raster/coproc_rtl.txt build/raster/coproc_frame
	@echo "coproc-bank2-check: PASS (integrated Bank-2 Config 2 280x192 161,280/161,280 pixels bit-exact)"

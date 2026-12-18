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
TEST_SRC   := test/test_a2fpga_trace.c
BRIDGE_SRC := test/test_a2fpga_bridge.c
FUZZ_SRC   := test/test_a2fpga_fuzz.c
CLI_SRC    := src/a2trace_main.c

BULKIO_SRC := src/a2fpga_bulkio.c
BULKIO_HDR := include/a2fpga_bulkio.h
BULKIO_TEST := test/test_a2fpga_bulkio.c
BENCH_SRC  := test/bench_bulkio_ab.c
A2EMU65    ?= $(shell command -v a2emu65 2>/dev/null)

.PHONY: all test test-asan bench clean

all: test

test: build/test_plain build/test_bridge build/test_fuzz build/a2trace \
      build/test_bulkio
	./build/test_plain
	./build/test_bridge
	./build/test_fuzz
	./build/test_bulkio
	sh test/run_cli_e2e.sh ./build/a2trace build/cli

test-asan: build/test_asan build/test_bridge_asan build/test_fuzz_asan \
           build/a2trace_asan build/test_bulkio_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_bridge_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_fuzz_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_bulkio_asan
	ASAN_OPTIONS=detect_leaks=0 sh test/run_cli_e2e.sh ./build/a2trace_asan build/cli-asan

# Matched A/B cycle benchmark (vrEmu6502 vs the bulkio model), run twice
# for reproducibility and under ASan/UBSan; cross-checks a2emu65 when the
# tool is on PATH.
bench: build/bench_bulkio build/bench_bulkio_asan
	sh test/run_bulkio_bench.sh ./build/bench_bulkio ./build/bench_bulkio_asan $(A2EMU65)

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

build/vrEmu6502.o: $(VENDOR_DIR)/vrEmu6502.c $(VENDOR_DIR)/vrEmu6502.h
	mkdir -p build
	$(CC) $(VENDOR_FLAGS) -c -o $@ $(VENDOR_DIR)/vrEmu6502.c

build/vrEmu6502_asan.o: $(VENDOR_DIR)/vrEmu6502.c $(VENDOR_DIR)/vrEmu6502.h
	mkdir -p build
	$(CC) $(VENDOR_FLAGS) -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -g -c -o $@ $(VENDOR_DIR)/vrEmu6502.c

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

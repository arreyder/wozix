# HOST build + tests for the A2-1665 end-to-end predictive offload bridge
# (A2FPGA observer -> RP2350 worker) and the vrEmu6502 workload replay.
#
# The RP2350 worker sources under ../wpu-rp2350 are imported verbatim
# from the A2-1661 tip (782dfb45) and compile with their upstream flags
# (-w); the new bridge/test code is warning-clean under -Werror.
CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror
ASAN_CFLAGS := $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g

WPU     := ../wpu-rp2350
FPGA    := ../wpu-fpga
VENDOR  := ../../tools/vendor/vrEmu6502/src
INC     := -Iinclude -I$(WPU) -I$(FPGA)/include -I../../tools -I$(VENDOR)

WORKER_SRC := $(WPU)/wpu_predict.c $(WPU)/wpu_snoop.c $(WPU)/wpu_mmio.c \
              $(WPU)/wpu_uov_svc.c $(WPU)/uov_verify.c
CORE_SRC   := src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c
CLIENT_SRC := src/wpu_e2e_client.c
CLIENT_HDR := include/wpu_e2e_client.h
MOS_MAUX   := ../../sdk/maux/bin/mos-maux-clang
A2EMU65    ?= $(shell command -v a2emu65 2>/dev/null)

.PHONY: all test test-asan bench fuzz multibank client-65c02 clean

all: test

# Imported worker sources: upstream flags (warning-clean upstream).
build/wpu_predict.o: $(WPU)/wpu_predict.c
	mkdir -p build
	$(CC) $(CFLAGS) -w $(INC) -c -o $@ $<
build/wpu_snoop.o: $(WPU)/wpu_snoop.c
	mkdir -p build
	$(CC) $(CFLAGS) -w $(INC) -c -o $@ $<
build/wpu_mmio.o: $(WPU)/wpu_mmio.c
	mkdir -p build
	$(CC) $(CFLAGS) -w $(INC) -c -o $@ $<
build/wpu_uov_svc.o: $(WPU)/wpu_uov_svc.c
	mkdir -p build
	$(CC) $(CFLAGS) -w $(INC) -c -o $@ $<
build/uov_verify.o: $(WPU)/uov_verify.c
	mkdir -p build
	$(CC) $(CFLAGS) -w $(INC) -c -o $@ $<

build/vrEmu6502.o: $(VENDOR)/vrEmu6502.c
	mkdir -p build
	$(CC) -O2 -w -DVR_EMU_6502_STATIC -I$(VENDOR) -c -o $@ $<
build/vrEmu6502_asan.o: $(VENDOR)/vrEmu6502.c
	mkdir -p build
	$(CC) -O2 -w -DVR_EMU_6502_STATIC -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -g -I$(VENDOR) -c -o $@ $<

WORKER_OBJS := build/wpu_predict.o build/wpu_snoop.o build/wpu_mmio.o \
               build/wpu_uov_svc.o build/uov_verify.o

build/wpu_e2e_bridge.o: src/wpu_e2e_bridge.c include/wpu_e2e_bridge.h
	mkdir -p build
	$(CC) $(CFLAGS) $(INC) -c -o $@ $<

build/test_bridge: test/test_wpu_e2e_bridge.c build/wpu_e2e_bridge.o $(WORKER_OBJS) build/a2fpga_capture.o
	mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ test/test_wpu_e2e_bridge.c \
	    build/wpu_e2e_bridge.o $(WORKER_OBJS) build/a2fpga_capture.o

build/a2fpga_capture.o: $(FPGA)/src/a2fpga_capture.c
	mkdir -p build
	$(CC) $(CFLAGS) $(INC) -c -o $@ $<

build/test_worker: $(WPU)/test/wpu_predict_host_test.c $(WPU)/test/wpu_snoop_host_test.c \
                   $(WPU)/test/wpu_mmio_host_test.c $(WORKER_OBJS)
	mkdir -p build
	$(CC) $(CFLAGS) -w $(INC) -o build/test_worker_predict \
	    $(WPU)/test/wpu_predict_host_test.c $(WORKER_OBJS)
	$(CC) $(CFLAGS) -w $(INC) -o build/test_worker_snoop \
	    $(WPU)/test/wpu_snoop_host_test.c $(WORKER_OBJS)
	$(CC) $(CFLAGS) -w $(INC) -o build/test_worker_mmio \
	    $(WPU)/test/wpu_mmio_host_test.c $(WORKER_OBJS)

build/test_emu65: $(WPU)/test/wpu_emu65_snoop_test.c $(WORKER_OBJS) build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) -w $(INC) -o $@ $(WPU)/test/wpu_emu65_snoop_test.c \
	    $(WORKER_OBJS) build/vrEmu6502.o

build/test_bridge_asan: test/test_wpu_e2e_bridge.c src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) $(INC) -w -o $@ test/test_wpu_e2e_bridge.c \
	    src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c

build/test_client: test/test_wpu_e2e_client.c $(CLIENT_SRC) $(CLIENT_HDR)
	mkdir -p build
	$(CC) $(CFLAGS) -Iinclude -o $@ test/test_wpu_e2e_client.c $(CLIENT_SRC)

build/test_client_asan: test/test_wpu_e2e_client.c $(CLIENT_SRC) $(CLIENT_HDR)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -Iinclude -o $@ test/test_wpu_e2e_client.c $(CLIENT_SRC)

build/test_multibank: test/test_wpu_e2e_multibank.c build/wpu_e2e_bridge.o $(WORKER_OBJS) build/a2fpga_capture.o
	mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ test/test_wpu_e2e_multibank.c \
	    build/wpu_e2e_bridge.o $(WORKER_OBJS) build/a2fpga_capture.o

build/test_multibank_asan: test/test_wpu_e2e_multibank.c src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) $(INC) -w -o $@ test/test_wpu_e2e_multibank.c \
	    src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c

build/test_fuzz: test/test_wpu_e2e_fuzz.c build/wpu_e2e_bridge.o $(WORKER_OBJS) build/a2fpga_capture.o
	mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ test/test_wpu_e2e_fuzz.c \
	    build/wpu_e2e_bridge.o $(WORKER_OBJS) build/a2fpga_capture.o

build/test_fuzz_asan: test/test_wpu_e2e_fuzz.c src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) $(INC) -w -o $@ test/test_wpu_e2e_fuzz.c \
	    src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c

# Clean 0-warning 65C02 compilation of the portable client.
client-65c02: $(CLIENT_SRC) $(CLIENT_HDR)
	mkdir -p build
	$(MOS_MAUX) -Oz -Wall -Wextra -Werror -Iinclude -c $(CLIENT_SRC) -o build/wpu_e2e_client_65c02.o
	@echo "wpu_e2e_client: 65C02 compile OK"

# Deterministic adversarial coherence fuzz: >=10k sequences, 0 stale serves.
fuzz: build/test_fuzz build/test_fuzz_asan
	./build/test_fuzz > build/fuzz-run1.txt
	./build/test_fuzz > build/fuzz-run2.txt
	cmp build/fuzz-run1.txt build/fuzz-run2.txt
	ASAN_OPTIONS=detect_leaks=0 ./build/test_fuzz_asan > build/fuzz-asan1.txt
	ASAN_OPTIONS=detect_leaks=0 ./build/test_fuzz_asan > build/fuzz-asan2.txt
	cmp build/fuzz-asan1.txt build/fuzz-asan2.txt
	cmp build/fuzz-run1.txt build/fuzz-asan1.txt
	@echo "wpu-e2e-fuzz: PASS (reproducible x2, plain + ASan/UBSan)"

build/bench_e2e: test/bench_wpu_e2e_ab.c build/wpu_e2e_bridge.o $(WORKER_OBJS) build/a2fpga_capture.o build/vrEmu6502.o
	mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ test/bench_wpu_e2e_ab.c \
	    build/wpu_e2e_bridge.o $(WORKER_OBJS) build/a2fpga_capture.o \
	    build/vrEmu6502.o

build/bench_e2e_asan: test/bench_wpu_e2e_ab.c src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c build/vrEmu6502_asan.o
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) $(INC) -w -o $@ test/bench_wpu_e2e_ab.c \
	    src/wpu_e2e_bridge.c $(WORKER_SRC) $(FPGA)/src/a2fpga_capture.c \
	    build/vrEmu6502_asan.o

test: build/test_bridge build/test_worker build/test_emu65 build/test_client build/test_multibank
	./build/test_bridge
	./build/test_worker_predict
	./build/test_worker_snoop
	./build/test_worker_mmio
	./build/test_emu65
	./build/test_client
	./build/test_multibank

test-asan: build/test_bridge_asan build/bench_e2e_asan build/test_client_asan build/test_multibank_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_bridge_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_client_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_multibank_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/bench_e2e_asan >/dev/null

bench: build/bench_e2e build/bench_e2e_asan
	sh test/run_wpu_e2e_bench.sh ./build/bench_e2e ./build/bench_e2e_asan $(A2EMU65)

# RamWorks multi-bank coherence: 0 stale serves across banks 0..3.
multibank: build/test_multibank build/test_multibank_asan
	./build/test_multibank > build/multibank-run1.txt
	./build/test_multibank > build/multibank-run2.txt
	cmp build/multibank-run1.txt build/multibank-run2.txt
	ASAN_OPTIONS=detect_leaks=0 ./build/test_multibank_asan > build/multibank-asan1.txt
	ASAN_OPTIONS=detect_leaks=0 ./build/test_multibank_asan > build/multibank-asan2.txt
	cmp build/multibank-asan1.txt build/multibank-asan2.txt
	cmp build/multibank-run1.txt build/multibank-asan1.txt
	@echo "wpu-e2e-multibank: PASS (reproducible x2, plain + ASan/UBSan)"

clean:
	rm -rf build

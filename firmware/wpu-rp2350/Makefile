# wpu-rp2350 — host build + tests, with an optional Pico SDK cross-build hook.
#
#   make            build build/libwpu.a
#   make test       plain + ASan/UBSan host tests (sanitizers skipped cleanly
#                   when the host cc does not support them)
#   make pico       Pico SDK cross-build; without PICO_SDK_PATH this prints a
#                   skip and succeeds, so host CI never needs the SDK
#   make clean
#
# The core has no host dependencies: the ring, the CRC and the protocol state
# machine are the same objects linked into the RP2350 firmware.

CC      ?= cc
AR      ?= ar
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -pedantic
INCDIR   = include
SRCDIR   = src
BUILD    = build

SRCS = $(SRCDIR)/wpu_crc.c \
       $(SRCDIR)/wpu_ring.c \
       $(SRCDIR)/wpu_proto.c \
       $(SRCDIR)/wpu_board_a2pico2.c \
       $(SRCDIR)/wpu_board_cogs.c
HDRS = $(INCDIR)/wpu_abi.h $(INCDIR)/wpu_bsp.h
OBJS = $(BUILD)/wpu_crc.o \
       $(BUILD)/wpu_ring.o \
       $(BUILD)/wpu_proto.o \
       $(BUILD)/wpu_board_a2pico2.o \
       $(BUILD)/wpu_board_cogs.o
TEST_SRC = test/test_wpu.c
LIB      = $(BUILD)/libwpu.a

# A2-1589: WSP_SVC_TRACE trace-capture bridge over the wpu-fpga a2trace_v1
# core; the service object is part of the default build, the loopback test
# drives real vrEmu6502 bus cycles through it.
FPGA_DIR  = ../wpu-fpga
FPGA_SRC  = $(FPGA_DIR)/src/a2fpga_capture.c $(FPGA_DIR)/src/a2fpga_replay.c
FPGA_HDRS = $(FPGA_DIR)/include/a2fpga_trace.h \
            $(FPGA_DIR)/include/a2fpga_capture.h $(FPGA_DIR)/include/a2fpga_replay.h
VENDOR_DIR = ../../tools/vendor/vrEmu6502/src
TRACE_OBJ  = $(BUILD)/wpu_trace_svc.o
TRACE_LIB_SRC = $(SRCDIR)/wpu_trace_svc.c $(FPGA_SRC)
TRACE_SRC  = tests/test_wpu_trace_wsp.c $(SRCS) $(TRACE_LIB_SRC)
HARNESS_SRC = tests/host_trace_device.c
TRACE_CFLAGS = -I$(INCDIR) -I$(FPGA_DIR)/include -I$(RT_DIR)/include \
               -I$(VENDOR_DIR)
VENDOR_TRACE_OBJ = $(BUILD)/vrEmu6502.o
VENDOR_TRACE_ASAN_OBJ = $(BUILD)/vrEmu6502_asan.o

# A2-1567: wpuctl client loopback (apps/maux/wpuctl_core.h) against the
# device proto + wpu_rp2350_bridge + wpu-runtime sources.
RT_DIR   = ../wpu-runtime
LOOP_SRC = tests/test_wpuctl_loopback.c $(SRCS) \
           $(RT_DIR)/src/wpu_verify.c $(RT_DIR)/src/wpu_vm.c \
           $(RT_DIR)/src/wpu_rp2350_bridge.c \
           $(SRCDIR)/wpu_trace_svc.c $(FPGA_SRC)
LOOP_HDRS = $(HDRS) $(RT_DIR)/include/wpu_mod.h \
           $(RT_DIR)/include/wpu_rp2350_bridge.h ../../apps/maux/wpuctl_core.h
LOOP_CFLAGS = -I$(INCDIR) -I$(RT_DIR)/include -I$(FPGA_DIR)/include \
              -I../../apps/maux
WORKLOAD_SRCS = $(wildcard $(RT_DIR)/workloads/*.wpuasm)
WORKLOAD_IMGS = $(patsubst $(RT_DIR)/workloads/%.wpuasm,$(BUILD)/workloads/%.wpu,$(WORKLOAD_SRCS))
WASM = ../../tools/wpuasm.py

.PHONY: all test test-plain test-sanitize pico clean

all: $(LIB) $(TRACE_OBJ)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: $(SRCDIR)/%.c $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -I$(INCDIR) -c $< -o $@

$(LIB): $(OBJS)
	$(AR) rcs $@ $^

# The trace service needs the wpu-fpga a2trace_v1 headers; it is not part
# of libwpu.a so the core archive stays free of cross-pillar objects.
# host_trace_device is the device side of the wpuctl trace e2e (the
# script runs it with the host-compiled wpuctl binary).
$(TRACE_OBJ): $(SRCDIR)/wpu_trace_svc.c $(HDRS) $(INCDIR)/wpu_trace_svc.h $(FPGA_HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -I$(INCDIR) -I$(FPGA_DIR)/include -c $< -o $@

$(VENDOR_TRACE_OBJ): $(VENDOR_DIR)/vrEmu6502.c $(VENDOR_DIR)/vrEmu6502.h | $(BUILD)
	$(CC) -O2 -w -DVR_EMU_6502_STATIC -I$(VENDOR_DIR) -c -o $@ $<

$(VENDOR_TRACE_ASAN_OBJ): $(VENDOR_DIR)/vrEmu6502.c $(VENDOR_DIR)/vrEmu6502.h | $(BUILD)
	$(CC) -O2 -w -DVR_EMU_6502_STATIC -I$(VENDOR_DIR) \
	    -fsanitize=address,undefined -fno-sanitize-recover=all -g -c -o $@ $<

# A2-1586: assemble the wpuasm workload modules for the loopback suite.
$(BUILD)/workloads/%.wpu: $(RT_DIR)/workloads/%.wpuasm $(WASM)
	mkdir -p $(BUILD)/workloads
	python3 $(WASM) asm $< -o $@

test: test-plain test-sanitize

RT_BRIDGE_SRC = $(RT_DIR)/src/wpu_verify.c $(RT_DIR)/src/wpu_vm.c \
                $(RT_DIR)/src/wpu_rp2350_bridge.c

$(BUILD)/host_trace_device: $(HARNESS_SRC) $(SRCS) $(TRACE_LIB_SRC) \
    $(RT_BRIDGE_SRC) $(VENDOR_TRACE_OBJ) $(HDRS) $(FPGA_HDRS) | $(BUILD)
	$(CC) $(CFLAGS) $(TRACE_CFLAGS) $(HARNESS_SRC) $(SRCS) $(TRACE_LIB_SRC) \
	    $(RT_BRIDGE_SRC) $(VENDOR_TRACE_OBJ) -o $@

test-plain: $(SRCS) $(TEST_SRC) $(HDRS) $(WORKLOAD_IMGS) $(VENDOR_TRACE_OBJ) \
    $(BUILD)/host_trace_device | $(BUILD)
	@echo "== wpu host tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) $(SRCS) $(TEST_SRC) -o $(BUILD)/test_wpu_plain
	$(BUILD)/test_wpu_plain
	@echo "== wpuctl loopback tests (plain) =="
	$(CC) $(CFLAGS) $(LOOP_CFLAGS) $(LOOP_SRC) -o $(BUILD)/test_wpuctl_loopback_plain
	$(BUILD)/test_wpuctl_loopback_plain $(BUILD)/workloads
	@echo "== WSP trace bridge tests (plain) =="
	$(CC) $(CFLAGS) $(TRACE_CFLAGS) $(TRACE_SRC) $(VENDOR_TRACE_OBJ) \
	    -o $(BUILD)/test_wpu_trace_wsp_plain
	$(BUILD)/test_wpu_trace_wsp_plain
	@echo "== wpuctl trace device harness (built above) =="
	ls -l $(BUILD)/host_trace_device >/dev/null

test-sanitize: $(SRCS) $(TEST_SRC) $(HDRS) $(WORKLOAD_IMGS) $(VENDOR_TRACE_ASAN_OBJ) | $(BUILD)
	@echo "== wpu host tests (asan+ubsan; skipped if unsupported) =="
	@if printf 'int main(void){return 0;}\n' > $(BUILD)/san_probe.c && \
	    $(CC) -fsanitize=address,undefined $(BUILD)/san_probe.c \
	        -o $(BUILD)/san_probe >/dev/null 2>&1; then \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        -I$(INCDIR) $(SRCS) $(TEST_SRC) -o $(BUILD)/test_wpu_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 $(BUILD)/test_wpu_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(LOOP_CFLAGS) $(LOOP_SRC) -o $(BUILD)/test_wpuctl_loopback_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpuctl_loopback_san $(BUILD)/workloads && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(TRACE_CFLAGS) $(TRACE_SRC) $(VENDOR_TRACE_ASAN_OBJ) \
	        -o $(BUILD)/test_wpu_trace_wsp_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_trace_wsp_san; \
	else \
	    echo "sanitizers unavailable - skipped"; \
	fi

# Optional cross-build.  Host CI has no SDK: this target must stay green.
pico:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "pico: PICO_SDK_PATH is not set - cross-build skipped (host CI stays green)"
else
	@echo "pico: PICO_SDK_PATH=$(PICO_SDK_PATH), PICO_BOARD=pico2"
	cmake -S pico -B $(BUILD)/pico -DPICO_SDK_PATH=$(PICO_SDK_PATH) -DPICO_BOARD=pico2
	cmake --build $(BUILD)/pico --parallel
	@echo "pico: first cross-build is a bench bring-up step; see docs/hardware/wpu/rp2350-bsp-architecture.md"
endif

clean:
	rm -rf $(BUILD)

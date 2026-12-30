# wpu-rp2350 — host build + tests, with an optional Pico SDK cross-build hook.
#
#   make            build build/libwpu.a
#   make test       plain + ASan/UBSan host tests (sanitizers skipped cleanly
#                   when the host cc does not support them)
#   make pico       Pico SDK cross-build; without PICO_SDK_PATH this prints an
#                   explicit WPU-PICO-SKIP "not qualified" verdict and
#                   succeeds, so host CI never needs the SDK
#   make pico-check same, but fails when the SDK is missing (bench/qual runs)
#   make clean
#
# The core has no host dependencies: the ring, the CRC and the protocol state
# machine are the same objects linked into the RP2350 firmware.

CC      ?= cc
WPU_PICO_USB_STDIO ?= ON
# A2-1882: link the GH20 chain predictor into the slot submit path.
WPU_GH20_PREDICT ?= OFF
AR      ?= ar
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -pedantic
INCDIR   = include
SRCDIR   = src
BUILD    = build

SRCS = $(SRCDIR)/wpu_crc.c \
       $(SRCDIR)/wpu_ring.c \
       $(SRCDIR)/wpu_proto.c \
       $(SRCDIR)/wpu_board_a2pico2.c \
       $(SRCDIR)/wpu_a2pico2_slot1.c \
       $(SRCDIR)/wpu_a2pico2_slot1_fast.c \
       $(SRCDIR)/wpu_rt_fast.c \
       $(SRCDIR)/wpu_sd_cache.c \
       $(SRCDIR)/wpu_res_store.c \
       $(SRCDIR)/wpu_a2pico2_slot1_rom.c \
       $(SRCDIR)/wpu_board_cogs.c \
       $(SRCDIR)/wpu_board_cogs_open.c \
       $(SRCDIR)/wpu_gpio_safe.c \
       $(SRCDIR)/wpu_usb_cdc.c
HDRS = $(INCDIR)/wpu_abi.h $(INCDIR)/wpu_bsp.h $(INCDIR)/wpu_usb_cdc.h \
       $(INCDIR)/wpu_gpio_safe.h $(INCDIR)/w5500_spi_iface.h \
       $(INCDIR)/wpu_a2pico2_slot1_rom.h \
       $(INCDIR)/wpu_a2pico2_slot1_fast.h $(INCDIR)/wpu_sd_cache.h \
       $(INCDIR)/wpu_res_store.h
OBJS = $(BUILD)/wpu_crc.o \
       $(BUILD)/wpu_ring.o \
       $(BUILD)/wpu_proto.o \
       $(BUILD)/wpu_board_a2pico2.o \
       $(BUILD)/wpu_board_cogs.o \
       $(BUILD)/wpu_board_cogs_open.o \
       $(BUILD)/wpu_gpio_safe.o

# A2-1900: the W5500 networking seam is its own archive so it can evolve and
# be released independently of the WPU compute core (spec section 4).
NET_SRCS = $(SRCDIR)/w5500_spi.c
NET_LIB  = $(BUILD)/libwpu-net.a
GPIO_SAFE_SRC = tests/test_wpu_gpio_safe.c
# A2-3595: spare standard A2Pico2 Slot 1 pre-flash qualification.
SPARE_SRC = tests/test_wpu_spare_a2pico2_slot1.c
SPARE_CFLAGS = -I$(INCDIR) -I. -I../../sdk/maux/include
# A2-3598: standard A2Pico2 Slot-1 pinout/PIO qualification.
SLOT1_SRC = tests/test_wpu_a2pico2_slot1.c
# A2-3607: the Core 1 wrapper itself, run against tests/fake-pico.
SLOT1_FW_SRC = tests/test_wpu_a2pico2_slot1_fw.c
SLOT1_FW_ARMED_SRC = tests/test_wpu_a2pico2_slot1_fw_armed.c
# A2-3659: upstream MIT oliverschmidt/a2pico @ 3dde515a (unmodified) +
# shared fake-Pico SDK runtime for the firmware wrapper host tests.
SLOT1_VENDOR_SRC = pico/vendor/a2pico/a2pico2.c
SLOT1_VENDOR_PLAIN_OBJ = $(BUILD)/a2pico2_host_plain.o
SLOT1_VENDOR_SAN_OBJ = $(BUILD)/a2pico2_host_san.o
FAKE_PICO_SRC = tests/fake-pico/fake_pico_sdk.c
SLOT1_FW_DEPS = pico/main_a2pico2_slot1.c $(SLOT1_VENDOR_SRC) $(FAKE_PICO_SRC) \
	pico/vendor/a2pico/a2pico.h pico/vendor/a2pico/a2pico2.pio $(wildcard tests/fake-pico/*.h tests/fake-pico/*/*.h tests/fake-pico/*/*/*.h)
GFX_DIR = ../wpu-gfx
RT_DIR = ../wpu-runtime
GFX_SRC = $(GFX_DIR)/src/wpu_gfx_core.c
SLOT1_FW_CFLAGS = -I$(INCDIR) -I. -Itests/fake-pico -I$(GFX_DIR)/include
SLOT1_FW_ARMED_CFLAGS = -DWPU_A2PICO2_SLOT1_ARMED=1 -DWPU_SLOT1_ACTIVITY_LED=1 $(SLOT1_FW_CFLAGS) -I$(RT_DIR)/include
# A2-3798 / gh#50: bounded $C180-$C186 executable slot-ROM template.
SLOT1_ROM_SRC = tests/test_wpu_a2pico2_slot1_rom.c
SLOT1_FW_EXEC_CFLAGS = -DWPU_A2PICO2_SLOT1_ARMED=1 -DWPU_A2PICO2_SLOT1_EXEC_ROM=1 $(SLOT1_FW_CFLAGS) -I$(RT_DIR)/include
SLOT1_FAST_SRC = tests/test_wpu_a2pico2_slot1_fast.c tests/test_wpu_rt_fast.c
SLOT1_FAST_CFLAGS = -I$(INCDIR) -I. -I../../sdk/maux/include -I$(RT_DIR)/include
SLOT1_FAST_RT_DEPS = $(RT_DIR)/src/wpu_verify.c $(RT_DIR)/src/wpu_vm.c
# A2-4294: Slot-1 GFX HAL bridge + portable core host suite.
SLOT1_GFX_TEST_SRC = tests/test_wpu_a2pico2_slot1_gfx.c
SLOT1_GFX_BRIDGE_SRC = $(SRCDIR)/wpu_a2pico2_slot1_gfx.c
SLOT1_GFX_TEST_DEPS = $(SLOT1_GFX_TEST_SRC) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_SRC) $(INCDIR)/wpu_a2pico2_slot1_fast.h $(INCDIR)/wpu_a2pico2_slot1_gfx.h
SLOT1_GFX_TEST_CFLAGS = -I$(INCDIR) -I. -I$(GFX_DIR)/include -I$(RT_DIR)/include
# A2-4305/A2-4308: closed-loop core -> fast plane -> FIFO -> woz_hgr.h
# plus the five fault-injection cases (plain + ASan/UBSan).
SLOT1_GFX_B0_TEST_SRC = tests/test_wpu_a2pico2_slot1_gfx_b0.c
SLOT1_GFX_B0_TEST_CFLAGS = $(SLOT1_GFX_TEST_CFLAGS) -I../../apps/maux -I../../sdk/maux/include
SLOT1_GFX_B0_TEST_DEPS = $(SLOT1_GFX_B0_TEST_SRC) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_SRC) $(INCDIR)/wpu_a2pico2_slot1_fast.h $(INCDIR)/wpu_a2pico2_slot1_gfx.h ../../apps/maux/woz_hgr.h
# A2-4318: frozen PG stream (wire_mode=1) closed-loop/fault host suite.
SLOT1_GFX_PG_TEST_SRC = tests/test_wpu_a2pico2_slot1_gfx_pg.c
SLOT1_GFX_PG_TEST_CFLAGS = $(SLOT1_GFX_TEST_CFLAGS) -I../../apps/maux -I../../sdk/maux/include
SLOT1_GFX_PG_TEST_DEPS = $(SLOT1_GFX_PG_TEST_SRC) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_SRC) $(INCDIR)/wpu_a2pico2_slot1_fast.h $(INCDIR)/wpu_a2pico2_slot1_gfx.h ../../apps/maux/woz_hgr.h
# The shared wpu-gfx core is C99 (its Makefile uses -std=c99 without
# -pedantic); build it as a separate object so RP2350 host files keep the
# strict C11 -pedantic warning set without touching the merged core.
GFX_HOST_CFLAGS = -std=c99 -O2 -Wall -Wextra -Werror -I$(GFX_DIR)/include -I$(RT_DIR)/include
GFX_HOST_PLAIN_OBJ = $(BUILD)/wpu_gfx_core_host_plain.o
GFX_HOST_SAN_OBJ = $(BUILD)/wpu_gfx_core_host_san.o

$(GFX_HOST_PLAIN_OBJ): $(GFX_SRC) $(wildcard $(GFX_DIR)/include/*.h) $(RT_DIR)/include/wpu_geom_ref.h | $(BUILD)
	$(CC) $(GFX_HOST_CFLAGS) -c $< -o $@

$(GFX_HOST_SAN_OBJ): $(GFX_SRC) $(wildcard $(GFX_DIR)/include/*.h) $(RT_DIR)/include/wpu_geom_ref.h | $(BUILD)
	$(CC) $(GFX_HOST_CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g -c $< -o $@
# A2-3672: standalone Slot-1 WPU offload bench binary at $0800, host 65C02
# simulator + real Slot-1 fast-plane model, and fallback differential test.
CC65_DIR ?= ../../toolchains/.install/cc65/bin
SLOT1_BENCH_SRC = bench/wpu_slot1_bench.s bench/wpu_slot1_bench_tables.inc
SLOT1_BENCH_CFG = bench/wpu_slot1_bench.cfg
SLOT1_BENCH_BIN = $(BUILD)/wpu_slot1_bench.bin
SLOT1_BENCH_LBL = $(BUILD)/wpu_slot1_bench.lbl
SLOT1_SIM_SRC = tests/wpu_slot1_sim.c
SLOT1_SIM_BIN = $(BUILD)/wpu_slot1_sim
SLOT1_BENCH_TEST = tests/test_wpu_slot1_bench.py
# A2-3684: 65C02 guest streaming probe (ops 3-8) + sim driver.
SLOT1_STREAM_SRC = bench/wpu_slot1_stream.s
SLOT1_STREAM_BIN = $(BUILD)/wpu_slot1_stream.bin
SLOT1_STREAM_LBL = $(BUILD)/wpu_slot1_stream.lbl
SLOT1_STREAM_TEST = tests/test_wpu_slot1_stream65.py
NET_TEST_SRC  = tests/test_w5500_spi.c
IND_TEST_SRC  = tests/test_w5500_independence.c
RES_TEST_SRC  = tests/test_wpu_res_store.c
IND_CFLAGS = -I$(INCDIR) -I$(RT_DIR)/include -I../../apps/maux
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

# A2-1875: host CDC simulator + ASan build (bench CLI --loopback-pty).
cdc-sim: build/wpu_cdc_sim build/wpu_cdc_sim_asan

# A2-1870: USB CDC framed transport tests (adapter + bridge over the stream).
CDC_SRC = tests/test_wpu_usb_cdc.c $(SRCS) \
          $(RT_DIR)/src/wpu_verify.c $(RT_DIR)/src/wpu_vm.c \
          $(RT_DIR)/src/wpu_rp2350_bridge.c
CDC_HDRS = $(HDRS) $(RT_DIR)/include/wpu_mod.h \
           $(RT_DIR)/include/wpu_rp2350_bridge.h $(RT_DIR)/include/wpu_refmod.h
CDC_CFLAGS = -I$(INCDIR) -I$(RT_DIR)/include

# A2-1875: host CDC simulator for scripts/wpu-cdc-bench.py (stdin/stdout).
CDC_LIB_SRC = $(SRCS) $(RT_DIR)/src/wpu_verify.c $(RT_DIR)/src/wpu_vm.c \
              $(RT_DIR)/src/wpu_rp2350_bridge.c
CDC_SIM_SRC = tests/wpu_cdc_sim.c
LOOP_CFLAGS = -I$(INCDIR) -I$(RT_DIR)/include -I$(FPGA_DIR)/include \
              -I../../apps/maux
WORKLOAD_SRCS = $(wildcard $(RT_DIR)/workloads/*.wpuasm)
WORKLOAD_IMGS = $(patsubst $(RT_DIR)/workloads/%.wpuasm,$(BUILD)/workloads/%.wpu,$(WORKLOAD_SRCS))
WASM = ../../tools/wpuasm.py

# A2-1865: RP2350 (Cortex-M33) cross-compile pipeline.  Every
# hardware-independent object that `make test` covers on the host is also
# compiled for the target with the strict warning set, partial-linked, and
# sized.  The full SDK/.uf2 link stays behind `make pico` and keeps the
# explicit WPU-PICO-SKIP verdict until PICO_SDK_PATH is provisioned.
CROSS_CC   ?= arm-none-eabi-gcc
CROSS_SIZE ?= arm-none-eabi-size
CROSS_DIR   = $(BUILD)/cross
CROSS_CFLAGS = -mcpu=cortex-m33 -mthumb -Os -std=c11 -Wall -Wextra -Werror \
               -pedantic -ffunction-sections -fdata-sections -DWPU_RP2350 \
               -fstack-usage \
               -I$(INCDIR) -I$(FPGA_DIR)/include -I$(RT_DIR)/include
CROSS_FIRMWARE_SRCS = $(SRCS) $(NET_SRCS) $(SRCDIR)/wpu_trace_svc.c wpu_mmio.c \
                      wpu_predict.c wpu_firmware.c $(FPGA_SRC) $(RT_DIR)/src/wpu_verify.c \
                      $(RT_DIR)/src/wpu_vm.c $(RT_DIR)/src/wpu_rp2350_bridge.c

# A2-1824: shared $C0nX profile decoder test (includes both maps + SDK).
PROF_SRC = wpu_mmio.c wpu_predict.c test/test_wpu_profile.c
PROF_HDRS = ../../sdk/maux/include/wpu_profile.h wpu_mmio.h

.PHONY: all test test-plain test-sanitize test-asan pico pico-slot1 pico-slot1-armed pico-slot1-exec pico-slot1-selftest pico-check crosscheck cdc-sim slot1-bench slot1-gfx-test slot1-gfx-b0-test slot1-gfx-pg-test clean

all: $(LIB) $(NET_LIB) $(TRACE_OBJ)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: $(SRCDIR)/%.c $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -I$(INCDIR) -c $< -o $@

# A2-3659: compiled verbatim upstream a2pico2.c uses GNU C extensions
# (binary literals, {} initializer) and an unused IRQ gpio argument; build
# it without -pedantic/-Wunused-parameter while our host code stays strict.
$(SLOT1_VENDOR_PLAIN_OBJ): $(SLOT1_VENDOR_SRC) $(SLOT1_FW_DEPS) | $(BUILD)
	$(CC) $(filter-out -pedantic,$(CFLAGS)) -Wno-unused-parameter \
	    -I$(INCDIR) -I. -Itests/fake-pico -c $< -o $@

$(SLOT1_VENDOR_SAN_OBJ): $(SLOT1_VENDOR_SRC) $(SLOT1_FW_DEPS) | $(BUILD)
	$(CC) $(filter-out -pedantic,$(CFLAGS)) -Wno-unused-parameter \
	    -fsanitize=address,undefined -fno-sanitize-recover=all -g \
	    -I$(INCDIR) -I. -Itests/fake-pico -c $< -o $@

$(LIB): $(OBJS)
	$(AR) rcs $@ $^

$(NET_LIB): $(NET_SRCS) $(INCDIR)/w5500_spi_iface.h | $(BUILD)
	$(CC) $(CFLAGS) -I$(INCDIR) -c $(NET_SRCS) -o $(BUILD)/w5500_spi.o
	$(AR) rcs $@ $(BUILD)/w5500_spi.o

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

# A2-3672: bare-metal Slot-1 WPU bench and its host 65C02 simulator.
slot1-bench: $(SLOT1_BENCH_BIN)

$(SLOT1_BENCH_BIN): $(SLOT1_BENCH_SRC) $(SLOT1_BENCH_CFG) | $(BUILD)
	@if [ ! -x "$(CC65_DIR)/ca65" ] || [ ! -x "$(CC65_DIR)/ld65" ]; then \
	    echo "ERROR: cc65 ca65/ld65 not found under CC65_DIR=$(CC65_DIR); set CC65_DIR to the cc65 bin directory" >&2; \
	    exit 1; \
	fi
	$(CC65_DIR)/ca65 --cpu 65C02 -I bench -o $(BUILD)/wpu_slot1_bench.o bench/wpu_slot1_bench.s
	$(CC65_DIR)/ld65 -C $(SLOT1_BENCH_CFG) -m $(BUILD)/wpu_slot1_bench.map \
	    -o $@ -Ln $(SLOT1_BENCH_LBL) $(BUILD)/wpu_slot1_bench.o

$(SLOT1_STREAM_BIN): $(SLOT1_STREAM_SRC) $(SLOT1_BENCH_CFG) | $(BUILD)
	@if [ ! -x "$(CC65_DIR)/ca65" ] || [ ! -x "$(CC65_DIR)/ld65" ]; then \
	    echo "ERROR: cc65 ca65/ld65 not found under CC65_DIR=$(CC65_DIR); set CC65_DIR to the cc65 bin directory" >&2; \
	    exit 1; \
	fi
	$(CC65_DIR)/ca65 --cpu 65C02 -I bench -o $(BUILD)/wpu_slot1_stream.o bench/wpu_slot1_stream.s
	$(CC65_DIR)/ld65 -C $(SLOT1_BENCH_CFG) -m $(BUILD)/wpu_slot1_stream.map \
	    -o $@ -Ln $(SLOT1_STREAM_LBL) $(BUILD)/wpu_slot1_stream.o

$(SLOT1_SIM_BIN): $(SLOT1_SIM_SRC) $(SRCDIR)/wpu_a2pico2_slot1_fast.c \
    $(INCDIR)/wpu_a2pico2_slot1_fast.h $(VENDOR_TRACE_OBJ) | $(BUILD)
	$(CC) $(CFLAGS) -I$(INCDIR) -I$(VENDOR_DIR) $(SLOT1_SIM_SRC) \
	    $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(VENDOR_TRACE_OBJ) -o $@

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

test-plain: $(SRCS) $(TEST_SRC) $(HDRS) $(PROF_SRC) $(PROF_HDRS) \
    $(WORKLOAD_IMGS) $(VENDOR_TRACE_OBJ) $(BUILD)/host_trace_device $(SLOT1_VENDOR_PLAIN_OBJ) \
    $(CDC_HDRS) $(NET_SRCS) $(GPIO_SAFE_SRC) $(SPARE_SRC) $(SLOT1_SRC) $(SLOT1_FW_SRC) $(SLOT1_FW_ARMED_SRC) $(SLOT1_FW_DEPS) $(NET_TEST_SRC) $(IND_TEST_SRC) $(RES_TEST_SRC) $(SLOT1_FAST_SRC) $(SLOT1_GFX_TEST_DEPS) $(SLOT1_GFX_B0_TEST_DEPS) $(SLOT1_GFX_PG_TEST_DEPS) $(GFX_HOST_PLAIN_OBJ) $(SLOT1_ROM_SRC) \
    $(SLOT1_BENCH_BIN) $(SLOT1_SIM_BIN) $(SLOT1_BENCH_TEST) \
    $(SLOT1_STREAM_BIN) $(SLOT1_STREAM_TEST) | $(BUILD)
	@echo "== wpu host tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) $(SRCS) $(TEST_SRC) -o $(BUILD)/test_wpu_plain
	$(BUILD)/test_wpu_plain
	@echo "== wpuctl loopback tests (plain) =="
	$(CC) $(CFLAGS) $(LOOP_CFLAGS) $(LOOP_SRC) -o $(BUILD)/test_wpuctl_loopback_plain
	$(BUILD)/test_wpuctl_loopback_plain $(BUILD)/workloads
	@echo "== wpu profile decoder tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) -I. -I../../sdk/maux/include $(PROF_SRC) -o $(BUILD)/test_wpu_profile_plain
	$(BUILD)/test_wpu_profile_plain
	@echo "== USB CDC framed transport tests (plain) =="
	$(CC) $(CFLAGS) $(CDC_CFLAGS) $(CDC_SRC) -o $(BUILD)/test_wpu_usb_cdc_plain
	$(BUILD)/test_wpu_usb_cdc_plain
	@echo "== WSP trace bridge tests (plain) =="
	$(CC) $(CFLAGS) $(TRACE_CFLAGS) $(TRACE_SRC) $(VENDOR_TRACE_OBJ) \
	    -o $(BUILD)/test_wpu_trace_wsp_plain
	$(BUILD)/test_wpu_trace_wsp_plain
	@echo "== wpuctl trace device harness (built above) =="
	ls -l $(BUILD)/host_trace_device >/dev/null
	@echo "== bus-safe GPIO startup tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) $(SRCS) $(GPIO_SAFE_SRC) \
	    -o $(BUILD)/test_wpu_gpio_safe_plain
	$(BUILD)/test_wpu_gpio_safe_plain
	@echo "== spare A2Pico2 Slot 1 qualification tests (plain) =="
	$(CC) $(CFLAGS) $(SPARE_CFLAGS) $(SRCS) wpu_mmio.c wpu_predict.c $(SPARE_SRC) \
	    -o $(BUILD)/test_wpu_spare_a2pico2_slot1_plain
	$(BUILD)/test_wpu_spare_a2pico2_slot1_plain
	@echo "== standard A2Pico2 Slot-1 tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) $(SRCS) $(SLOT1_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_plain
	$(BUILD)/test_wpu_a2pico2_slot1_plain
	@echo "== standard A2Pico2 Slot-1 firmware wrapper tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_FW_CFLAGS) $(SRCS) $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(FAKE_PICO_SRC) $(SLOT1_VENDOR_PLAIN_OBJ) $(SLOT1_FW_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_fw_plain
	$(BUILD)/test_wpu_a2pico2_slot1_fw_plain
	@echo "== armed A2Pico2 Slot-1 firmware wrapper tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_FW_ARMED_CFLAGS) $(SRCS) $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(FAKE_PICO_SRC) $(SLOT1_VENDOR_PLAIN_OBJ) $(SLOT1_FW_ARMED_SRC) $(SLOT1_FAST_RT_DEPS) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_fw_armed_plain
	$(BUILD)/test_wpu_a2pico2_slot1_fw_armed_plain
	@echo "== Slot-1 executable ROM template + 65C02 simulator tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) -I$(VENDOR_DIR) $(SLOT1_ROM_SRC) \
	    $(SRCDIR)/wpu_a2pico2_slot1_rom.c $(VENDOR_TRACE_OBJ) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_rom_plain
	$(BUILD)/test_wpu_a2pico2_slot1_rom_plain
	@echo "== armed+exec A2Pico2 Slot-1 firmware wrapper tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_FW_EXEC_CFLAGS) $(SRCS) $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(FAKE_PICO_SRC) $(SLOT1_VENDOR_PLAIN_OBJ) $(SLOT1_FW_ARMED_SRC) $(SLOT1_FAST_RT_DEPS) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_fw_exec_plain
	$(BUILD)/test_wpu_a2pico2_slot1_fw_exec_plain
	@echo "== armed Slot-1 fast plane tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_FAST_CFLAGS) $(SRCS) wpu_mmio.c wpu_predict.c uov_verify.c $(SLOT1_FAST_RT_DEPS) $(SLOT1_FAST_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_fast_plain
	$(BUILD)/test_wpu_a2pico2_slot1_fast_plain
	@echo "== W5500 SPI seam tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) $(NET_SRCS) $(NET_TEST_SRC) \
	    -o $(BUILD)/test_w5500_spi_plain
	$(BUILD)/test_w5500_spi_plain
	@echo "== W5500/compute independence tests (plain) =="
	$(CC) $(CFLAGS) $(IND_CFLAGS) $(SRCS) $(RT_BRIDGE_SRC) $(NET_SRCS) \
	    $(IND_TEST_SRC) -o $(BUILD)/test_w5500_independence_plain
	$(BUILD)/test_w5500_independence_plain
	@echo "== Slot-1 A2Pico2 GFX HAL bridge host tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_GFX_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(SLOT1_GFX_TEST_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_plain
	$(BUILD)/test_wpu_a2pico2_slot1_gfx_plain
	@echo "== Slot-1 A2Pico2 GFX B0 closed-loop/fault tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_GFX_B0_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(SLOT1_GFX_B0_TEST_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_b0_plain
	$(BUILD)/test_wpu_a2pico2_slot1_gfx_b0_plain
	@echo "== Slot-1 A2Pico2 GFX PG closed-loop/fault tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_GFX_PG_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(SLOT1_GFX_PG_TEST_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_pg_plain
	$(BUILD)/test_wpu_a2pico2_slot1_gfx_pg_plain
	@echo "== Slot-1 WPU offload bench + fallback differential tests (plain) =="
	python3 $(SLOT1_BENCH_TEST) --bin $(SLOT1_BENCH_BIN) --lbl $(SLOT1_BENCH_LBL) \
	    --sim $(SLOT1_SIM_BIN) --work $(BUILD)/slot1-bench-test \
	    --json $(BUILD)/slot1-bench-report.json
	@echo "== Slot-1 WPU streaming guest tests (65C02 sim, plain) =="
	python3 $(SLOT1_STREAM_TEST) --bin $(SLOT1_STREAM_BIN) --lbl $(SLOT1_STREAM_LBL) \
	    --sim $(SLOT1_SIM_BIN) --work $(BUILD)/slot1-stream-test \
	    --json $(BUILD)/slot1-stream-report.json
	@echo "== WPU resource handle store tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) $(RES_TEST_SRC) $(SRCDIR)/wpu_res_store.c \
	    -o $(BUILD)/test_wpu_res_store_plain
	$(BUILD)/test_wpu_res_store_plain

# A2-1912: `test-asan` is the conventional alias for the sanitizer suite.
test-asan: test-sanitize

test-sanitize: $(SRCS) $(TEST_SRC) $(HDRS) $(PROF_SRC) $(PROF_HDRS) \
    $(WORKLOAD_IMGS) $(VENDOR_TRACE_ASAN_OBJ) $(SLOT1_VENDOR_SAN_OBJ) $(CDC_HDRS) $(NET_SRCS) \
    $(GPIO_SAFE_SRC) $(SPARE_SRC) $(SLOT1_SRC) $(SLOT1_FW_SRC) $(SLOT1_FW_ARMED_SRC) $(SLOT1_FW_DEPS) \
    $(NET_TEST_SRC) $(IND_TEST_SRC) $(RES_TEST_SRC) $(SLOT1_FAST_SRC) $(SLOT1_GFX_TEST_DEPS) $(SLOT1_GFX_B0_TEST_DEPS) $(SLOT1_GFX_PG_TEST_DEPS) $(GFX_HOST_SAN_OBJ) $(SLOT1_ROM_SRC) $(SLOT1_BENCH_BIN) $(SLOT1_BENCH_TEST) $(SLOT1_STREAM_BIN) $(SLOT1_STREAM_TEST) | $(BUILD)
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
	        -I$(INCDIR) -I. -I../../sdk/maux/include $(PROF_SRC) \
	        -o $(BUILD)/test_wpu_profile_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_profile_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(CDC_CFLAGS) $(CDC_SRC) -o $(BUILD)/test_wpu_usb_cdc_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_usb_cdc_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(TRACE_CFLAGS) $(TRACE_SRC) $(VENDOR_TRACE_ASAN_OBJ) \
	        -o $(BUILD)/test_wpu_trace_wsp_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_trace_wsp_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        -I$(INCDIR) $(SRCS) $(GPIO_SAFE_SRC) \
	        -o $(BUILD)/test_wpu_gpio_safe_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_gpio_safe_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SPARE_CFLAGS) $(SRCS) wpu_mmio.c wpu_predict.c $(SPARE_SRC) \
	        -o $(BUILD)/test_wpu_spare_a2pico2_slot1_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_spare_a2pico2_slot1_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        -I$(INCDIR) $(SRCS) $(SLOT1_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_FW_CFLAGS) $(SRCS) $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(FAKE_PICO_SRC) $(SLOT1_VENDOR_SAN_OBJ) $(SLOT1_FW_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_fw_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_fw_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_FW_ARMED_CFLAGS) $(SRCS) $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(FAKE_PICO_SRC) $(SLOT1_VENDOR_SAN_OBJ) $(SLOT1_FW_ARMED_SRC) $(SLOT1_FAST_RT_DEPS) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_fw_armed_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_fw_armed_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        -I$(INCDIR) $(NET_SRCS) $(NET_TEST_SRC) \
	        -o $(BUILD)/test_w5500_spi_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_w5500_spi_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_FAST_CFLAGS) $(SRCS) wpu_mmio.c wpu_predict.c uov_verify.c $(SLOT1_FAST_RT_DEPS) $(SLOT1_FAST_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_fast_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_fast_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        -I$(INCDIR) -I$(VENDOR_DIR) $(SLOT1_ROM_SRC) \
	        $(SRCDIR)/wpu_a2pico2_slot1_rom.c $(VENDOR_TRACE_ASAN_OBJ) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_rom_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_rom_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_FW_EXEC_CFLAGS) $(SRCS) $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(FAKE_PICO_SRC) $(SLOT1_VENDOR_SAN_OBJ) $(SLOT1_FW_ARMED_SRC) $(SLOT1_FAST_RT_DEPS) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_fw_exec_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_fw_exec_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_GFX_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(SLOT1_GFX_TEST_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_gfx_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_GFX_B0_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(SLOT1_GFX_B0_TEST_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_b0_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_gfx_b0_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_GFX_PG_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(SLOT1_GFX_PG_TEST_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_pg_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_gfx_pg_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(IND_CFLAGS) $(SRCS) $(RT_BRIDGE_SRC) $(NET_SRCS) $(IND_TEST_SRC) \
	        -o $(BUILD)/test_w5500_independence_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_w5500_independence_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        -I$(INCDIR) $(RES_TEST_SRC) $(SRCDIR)/wpu_res_store.c \
	        -o $(BUILD)/test_wpu_res_store_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_res_store_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g \
	        -I$(INCDIR) -I$(VENDOR_DIR) $(SLOT1_SIM_SRC) \
	        $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(VENDOR_TRACE_ASAN_OBJ) \
	        -o $(BUILD)/wpu_slot1_sim_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        python3 $(SLOT1_BENCH_TEST) --bin $(SLOT1_BENCH_BIN) \
	        --lbl $(SLOT1_BENCH_LBL) --sim $(BUILD)/wpu_slot1_sim_san \
	        --work $(BUILD)/slot1-bench-test-san \
	        --json $(BUILD)/slot1-bench-report-san.json && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        python3 $(SLOT1_STREAM_TEST) --bin $(SLOT1_STREAM_BIN) \
	        --lbl $(SLOT1_STREAM_LBL) --sim $(BUILD)/wpu_slot1_sim_san \
	        --work $(BUILD)/slot1-stream-test-san \
	        --json $(BUILD)/slot1-stream-report-san.json; \
	else \
	    echo "sanitizers unavailable - skipped"; \
	fi

# Optional cross-build.  Host CI has no SDK: this target must stay green,
# but its no-SDK outcome is an explicit SKIP verdict (A2-1824) -- never a
# silent pass.  The WPU-PICO-SKIP token makes "not qualified"
# greppable; `make pico-check` is the loud variant that fails instead
# of skipping for bench/qualification runs.
pico:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "WPU-PICO-SKIP: pico cross-build not qualified (PICO_SDK_PATH is not set); host CI stays green"
else
	@echo "pico: PICO_SDK_PATH=$(PICO_SDK_PATH), PICO_BOARD=pico2"
	cmake -S pico -B $(BUILD)/pico -DPICO_SDK_PATH=$(PICO_SDK_PATH) -DPICO_BOARD=pico2 -DWPU_PICO_USB_STDIO=$(WPU_PICO_USB_STDIO) -DWPU_GH20_PREDICT=$(WPU_GH20_PREDICT)
	cmake --build $(BUILD)/pico --parallel
	@echo "pico: cross-build OK (bench bring-up step; see docs/hardware/wpu/rp2350-bsp-architecture.md)"
endif

# Opt-in Slot-1 image for the standard A2Pico2, in its own build tree so
# the board selection never leaks into `make pico`. Never flashes.
pico-slot1:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "WPU-PICO-SKIP: pico cross-build not qualified (PICO_SDK_PATH is not set); host CI stays green"
else
	cmake -S pico -B $(BUILD)/pico-slot1 -DPICO_SDK_PATH=$(PICO_SDK_PATH) -DPICO_BOARD=a2pico2 -DWPU_PICO_USB_STDIO=$(WPU_PICO_USB_STDIO)
	cmake --build $(BUILD)/pico-slot1 --parallel $${A2_MAKE_JOBS:-4}
endif

# Opt-in armed Slot-1 fast-WPU image (A2-3627), its own build tree.
pico-slot1-armed:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "WPU-PICO-SKIP: pico cross-build not qualified (PICO_SDK_PATH is not set); host CI stays green"
else
	cmake -S pico -B $(BUILD)/pico-slot1-armed -DPICO_SDK_PATH=$(PICO_SDK_PATH) -DPICO_BOARD=a2pico2 -DWPU_PICO_USB_STDIO=$(WPU_PICO_USB_STDIO) -DWPU_A2PICO2_SLOT1_ARMED=ON
	cmake --build $(BUILD)/pico-slot1-armed --parallel
endif

# A2-3798 / gh#50: opt-in armed Slot-1 image with the bounded $C180-$C186
# executable ROM template enabled on the cold IOSEL path (never flashed by
# automation; owner approval required).
pico-slot1-exec:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "WPU-PICO-SKIP: pico cross-build not qualified (PICO_SDK_PATH is not set); host CI stays green"
else
	cmake -S pico -B $(BUILD)/pico-slot1-exec -DPICO_SDK_PATH=$(PICO_SDK_PATH) -DPICO_BOARD=a2pico2 -DWPU_PICO_USB_STDIO=$(WPU_PICO_USB_STDIO) -DWPU_A2PICO2_SLOT1_ARMED=ON -DWPU_A2PICO2_SLOT1_EXEC_ROM=ON
	cmake --build $(BUILD)/pico-slot1-exec --parallel $${A2_MAKE_JOBS:-4}
endif

# A2-3659: unseated Slot-1 bench latency self-test (gpio_set_inover +
# pio0->dbg_padoe + DWT CYCCNT over USB CDC). Separate build tree; the
# self-test code is compiled OUT of pico-slot1 and pico-slot1-armed.
pico-slot1-selftest:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "WPU-PICO-SKIP: pico cross-build not qualified (PICO_SDK_PATH is not set); host CI stays green"
else
	cmake -S pico -B $(BUILD)/pico-slot1-selftest -DPICO_SDK_PATH=$(PICO_SDK_PATH) -DPICO_BOARD=a2pico2 -DWPU_PICO_USB_STDIO=$(WPU_PICO_USB_STDIO) -DWPU_SELFTEST_BENCH=ON
	cmake --build $(BUILD)/pico-slot1-selftest --parallel $${A2_MAKE_JOBS:-4}
endif

pico-check:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "WPU-PICO-SKIP: pico cross-build NOT QUALIFIED (PICO_SDK_PATH is not set)" >&2
	@exit 1
else
	@echo "pico-check: PICO_SDK_PATH is set; the cross-build is required"
endif

# A2-1865: cross-compile every hardware-independent RP2350 source for
# Cortex-M33 (-Os), partial-link the objects (no SDK needed for this step),
# and report the exact .text/.rodata/.bss footprint.  `make pico` remains
# the only path to a .uf2 and prints WPU-PICO-SKIP without the SDK.
crosscheck:
	@command -v $(CROSS_CC) >/dev/null 2>&1 || { \
	    echo "crosscheck: $(CROSS_CC) not found (install gcc-arm-none-eabi)"; exit 2; }
	@mkdir -p $(CROSS_DIR)
	@n=0; objs=""; \
	for s in $(CROSS_FIRMWARE_SRCS); do \
	    o=$(CROSS_DIR)/$$(basename $$s .c).o; \
	    $(CROSS_CC) $(CROSS_CFLAGS) -c $$s -o $$o || exit 1; \
	    objs="$$objs $$o"; n=$$((n+1)); \
	done; \
	$(CROSS_CC) -mcpu=cortex-m33 -mthumb -nostdlib -r -o $(CROSS_DIR)/libwpu-rp2350.o $$objs || exit 1; \
	echo "crosscheck: $$n objects compiled, 0 warnings (-mcpu=cortex-m33 -mthumb -Os)"; \
	echo "crosscheck: -fstack-usage reports in $(CROSS_DIR)/*.su"; \
	$(CROSS_SIZE) -A $(CROSS_DIR)/libwpu-rp2350.o > $(CROSS_DIR)/sizes.txt; \
	if [ -z "$(PICO_SDK_PATH)" ]; then \
	    echo "WPU-PICO-SKIP: full .uf2 link not qualified (PICO_SDK_PATH is not set); crosscheck sizes above"; \
	else \
	    echo "crosscheck: PICO_SDK_PATH set; run 'make pico' for the .uf2 link"; \
	fi

# A2-1875: host CDC simulator (plain + ASan/UBSan) for the bench CLI.
build/wpu_cdc_sim: $(CDC_SIM_SRC) $(CDC_LIB_SRC) $(CDC_HDRS)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(CDC_CFLAGS) -o $@ $(CDC_SIM_SRC) $(CDC_LIB_SRC)

build/wpu_cdc_sim_asan: $(CDC_SIM_SRC) $(CDC_LIB_SRC) $(CDC_HDRS)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g \
	    $(CDC_CFLAGS) -o $@ $(CDC_SIM_SRC) $(CDC_LIB_SRC)

# A2-4294: targeted host runner for scripts/host-tests.d CI drop-in.
slot1-gfx-test: $(SLOT1_GFX_TEST_DEPS) $(GFX_HOST_PLAIN_OBJ) $(GFX_HOST_SAN_OBJ) | $(BUILD)
	@echo "== Slot-1 A2Pico2 GFX HAL bridge host tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_GFX_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(SLOT1_GFX_TEST_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_plain
	$(BUILD)/test_wpu_a2pico2_slot1_gfx_plain
	@echo "== Slot-1 A2Pico2 GFX HAL bridge host tests (asan+ubsan; skipped if unsupported) =="
	@if printf 'int main(void){return 0;}\n' > $(BUILD)/san_probe.c && \
	    $(CC) -fsanitize=address,undefined $(BUILD)/san_probe.c \
	        -o $(BUILD)/san_probe >/dev/null 2>&1; then \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_GFX_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(SLOT1_GFX_TEST_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_gfx_san; \
	else \
	    echo "sanitizers unavailable - skipped"; \
	fi

slot1-gfx-b0-test: $(SLOT1_GFX_B0_TEST_DEPS) $(SLOT1_GFX_PG_TEST_DEPS) $(GFX_HOST_PLAIN_OBJ) $(GFX_HOST_SAN_OBJ) | $(BUILD)
	@echo "== Slot-1 A2Pico2 GFX B0 closed-loop/fault tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_GFX_B0_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(SLOT1_GFX_B0_TEST_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_b0_plain
	$(BUILD)/test_wpu_a2pico2_slot1_gfx_b0_plain
	@echo "== Slot-1 A2Pico2 GFX B0 closed-loop/fault tests (asan+ubsan; skipped if unsupported) =="
	@if printf 'int main(void){return 0;}\n' > $(BUILD)/san_probe.c && \
	    $(CC) -fsanitize=address,undefined $(BUILD)/san_probe.c \
	        -o $(BUILD)/san_probe >/dev/null 2>&1; then \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_GFX_B0_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(SLOT1_GFX_B0_TEST_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_b0_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_gfx_b0_san; \
	else \
	    echo "sanitizers unavailable - skipped"; \
	fi

slot1-gfx-pg-test: $(SLOT1_GFX_PG_TEST_DEPS) $(GFX_HOST_PLAIN_OBJ) $(GFX_HOST_SAN_OBJ) | $(BUILD)
	@echo "== Slot-1 A2Pico2 GFX PG closed-loop/fault tests (plain) =="
	$(CC) $(CFLAGS) $(SLOT1_GFX_PG_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_PLAIN_OBJ) $(SLOT1_GFX_PG_TEST_SRC) \
	    -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_pg_plain
	$(BUILD)/test_wpu_a2pico2_slot1_gfx_pg_plain
	@echo "== Slot-1 A2Pico2 GFX PG closed-loop/fault tests (asan+ubsan) =="
	@if printf 'int main(void){return 0;}\n' > $(BUILD)/san_probe.c && \
	    $(CC) -fsanitize=address,undefined $(BUILD)/san_probe.c \
	        -o $(BUILD)/san_probe >/dev/null 2>&1; then \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        $(SLOT1_GFX_PG_TEST_CFLAGS) $(SRCDIR)/wpu_a2pico2_slot1_fast.c $(SLOT1_GFX_BRIDGE_SRC) $(GFX_HOST_SAN_OBJ) $(SLOT1_GFX_PG_TEST_SRC) \
	        -o $(BUILD)/test_wpu_a2pico2_slot1_gfx_pg_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_a2pico2_slot1_gfx_pg_san; \
	else \
	    echo "sanitizers unavailable - skipped"; \
	fi

clean:
	rm -rf $(BUILD)

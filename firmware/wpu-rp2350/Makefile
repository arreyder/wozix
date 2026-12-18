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

# A2-1567: wpuctl client loopback (apps/maux/wpuctl_core.h) against the
# device proto + wpu_rp2350_bridge + wpu-runtime sources.
RT_DIR   = ../wpu-runtime
LOOP_SRC = tests/test_wpuctl_loopback.c $(SRCS) \
           $(RT_DIR)/src/wpu_verify.c $(RT_DIR)/src/wpu_vm.c \
           $(RT_DIR)/src/wpu_rp2350_bridge.c
LOOP_HDRS = $(HDRS) $(RT_DIR)/include/wpu_mod.h \
           $(RT_DIR)/include/wpu_rp2350_bridge.h ../../apps/maux/wpuctl_core.h
LOOP_CFLAGS = -I$(INCDIR) -I$(RT_DIR)/include -I../../apps/maux

# A2-1824: shared $C0nX profile decoder test (includes both maps + SDK).
PROF_SRC = wpu_mmio.c test/test_wpu_profile.c
PROF_HDRS = ../../sdk/maux/include/wpu_profile.h wpu_mmio.h

.PHONY: all test test-plain test-sanitize pico pico-check clean

all: $(LIB)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: $(SRCDIR)/%.c $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -I$(INCDIR) -c $< -o $@

$(LIB): $(OBJS)
	$(AR) rcs $@ $^

test: test-plain test-sanitize

test-plain: $(SRCS) $(TEST_SRC) $(HDRS) $(PROF_SRC) $(PROF_HDRS) | $(BUILD)
	@echo "== wpu host tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) $(SRCS) $(TEST_SRC) -o $(BUILD)/test_wpu_plain
	$(BUILD)/test_wpu_plain
	@echo "== wpuctl loopback tests (plain) =="
	$(CC) $(CFLAGS) $(LOOP_CFLAGS) $(LOOP_SRC) -o $(BUILD)/test_wpuctl_loopback_plain
	$(BUILD)/test_wpuctl_loopback_plain
	@echo "== wpu profile decoder tests (plain) =="
	$(CC) $(CFLAGS) -I$(INCDIR) -I. -I../../sdk/maux/include $(PROF_SRC) -o $(BUILD)/test_wpu_profile_plain
	$(BUILD)/test_wpu_profile_plain

test-sanitize: $(SRCS) $(TEST_SRC) $(HDRS) $(PROF_SRC) $(PROF_HDRS) | $(BUILD)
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
	        $(BUILD)/test_wpuctl_loopback_san && \
	    $(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all \
	        -I$(INCDIR) -I. -I../../sdk/maux/include $(PROF_SRC) \
	        -o $(BUILD)/test_wpu_profile_san && \
	    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	        $(BUILD)/test_wpu_profile_san; \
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
	cmake -S pico -B $(BUILD)/pico -DPICO_SDK_PATH=$(PICO_SDK_PATH) -DPICO_BOARD=pico2
	cmake --build $(BUILD)/pico --parallel
	@echo "pico: cross-build OK (bench bring-up step; see docs/hardware/wpu/rp2350-bsp-architecture.md)"
endif

pico-check:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "WPU-PICO-SKIP: pico cross-build NOT QUALIFIED (PICO_SDK_PATH is not set)" >&2
	@exit 1
else
	@echo "pico-check: PICO_SDK_PATH is set; the cross-build is required"
endif

clean:
	rm -rf $(BUILD)

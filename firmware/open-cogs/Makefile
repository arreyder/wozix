# Open CoGS Slice 1A host build. Portable C core only: no Pico SDK
# headers are required, so the same sources compile for host GCC and
# for arm-none-eabi, and the PIO file is assembled when pioasm exists.
CC = cc
ARM_CC ?= arm-none-eabi-gcc
CFLAGS = -std=c11 -Wall -Wextra -Werror -O2 -g -Iinclude
BUILD = build
TESTBIN = $(BUILD)/test_open_cogs_proto
W5500BIN = $(BUILD)/test_open_cogs_w5500
SRCS = src/cogs_proto.c src/cogs_bus_model.c
TESTSRC = test/test_open_cogs_proto.c
W5500SRCS = src/cogs_w5500.c
W5500TEST = test/test_open_cogs_w5500.c
SANFLAGS = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
ARM_CPU ?= -mcpu=cortex-m33 -mthumb -mfloat-abi=soft
ARM_SRCS = src/cogs_proto.c src/cogs_bus_model.c src/cogs_w5500.c

.PHONY: all test test-asan clean pioasm-check arm-check rp2350

# Phase 1C RP2350 image (opt-in). Auto-detects the lab's pinned SDK.
PICO_SDK_PATH ?= $(firstword $(wildcard $(A2_PICO_SDK_PATH) $(CURDIR)/../../../../tools/pico-sdk-2.1.1 $(CURDIR)/../../../tools/pico-sdk-2.1.1))

all: $(TESTBIN) $(W5500BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(TESTBIN): $(SRCS) $(TESTSRC) include/cogs_proto.h include/cogs_pinmap.h include/cogs_bus_model.h | $(BUILD)
	$(CC) $(CFLAGS) -pthread -o $@ $(SRCS) $(TESTSRC)

$(W5500BIN): $(W5500SRCS) $(W5500TEST) include/cogs_w5500.h include/cogs_pinmap.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(W5500SRCS) $(W5500TEST)

pioasm-check: | $(BUILD)
	@if command -v pioasm >/dev/null 2>&1; then \
		echo "pioasm: assembling pio/cogs_bus.pio"; \
		pioasm pio/cogs_bus.pio $(BUILD)/cogs_bus.pio.h; \
	else \
		echo "pioasm: NOT FOUND in PATH (PIO syntax HOST-only, unchecked)"; \
	fi

arm-check: | $(BUILD)
	@if command -v $(ARM_CC) >/dev/null 2>&1; then \
		echo "arm: compiling core with $(ARM_CC)" && \
		mkdir -p $(BUILD)/arm && \
		for f in $(ARM_SRCS); do \
			CCACHE_DISABLE=1 $(ARM_CC) $(CFLAGS) -Os $(ARM_CPU) -c $$f -o $(BUILD)/arm/$$(basename $$f .c).o || exit 1; \
		done && \
		arm-none-eabi-size $(BUILD)/arm/*.o; \
	else \
		echo "arm: $(ARM_CC) NOT FOUND (host GCC only)"; \
	fi

test: $(TESTBIN) $(W5500BIN) pioasm-check arm-check
	./$(TESTBIN)
	./$(W5500BIN)

test-asan: | $(BUILD)
	$(CC) $(CFLAGS) -O1 $(SANFLAGS) -pthread -o $(BUILD)/asan_proto $(SRCS) $(TESTSRC)
	$(CC) $(CFLAGS) -O1 $(SANFLAGS) -o $(BUILD)/asan_w5500 $(W5500SRCS) $(W5500TEST)
	ASAN_OPTIONS=detect_leaks=1 ./$(BUILD)/asan_proto
	ASAN_OPTIONS=detect_leaks=1 ./$(BUILD)/asan_w5500

rp2350:
ifeq ($(strip $(PICO_SDK_PATH)),)
	@echo "COGS-PICO-SKIP: PICO_SDK_PATH not set; host tests unaffected"
else
	cmake -S bsp/rp2350 -B $(BUILD)/rp2350 -DPICO_SDK_PATH=$(PICO_SDK_PATH)
	$(MAKE) -C $(BUILD)/rp2350 -j4 open_cogs
	arm-none-eabi-size $(BUILD)/rp2350/open_cogs.elf
endif

clean:
	rm -rf $(BUILD)

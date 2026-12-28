# Open CoGS Slice 1A host build. Portable C core only: no Pico SDK
# headers are required, so the same sources compile for host GCC and
# for arm-none-eabi, and the PIO file is assembled when pioasm exists.
CC = cc
ARM_CC ?= arm-none-eabi-gcc
CFLAGS = -std=c11 -Wall -Wextra -Werror -O2 -g -Iinclude
BUILD = build
TESTBIN = $(BUILD)/test_open_cogs_proto
SRCS = src/cogs_proto.c src/cogs_bus_model.c
TESTSRC = test/test_open_cogs_proto.c

.PHONY: all test clean pioasm-check arm-check

all: $(TESTBIN)

$(BUILD):
	mkdir -p $(BUILD)

$(TESTBIN): $(SRCS) $(TESTSRC) include/cogs_proto.h include/cogs_pinmap.h include/cogs_bus_model.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(TESTSRC)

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
		CCACHE_DISABLE=1 $(ARM_CC) $(CFLAGS) -c src/cogs_proto.c -o $(BUILD)/arm/cogs_proto.o && \
		CCACHE_DISABLE=1 $(ARM_CC) $(CFLAGS) -c src/cogs_bus_model.c -o $(BUILD)/arm/cogs_bus_model.o; \
	else \
		echo "arm: $(ARM_CC) NOT FOUND (host GCC only)"; \
	fi

test: $(TESTBIN) pioasm-check arm-check
	./$(TESTBIN)

clean:
	rm -rf $(BUILD)

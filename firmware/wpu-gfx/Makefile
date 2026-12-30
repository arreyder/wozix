# wpu-gfx host qualification (A2-4243). JOBS capped by caller (A2_MAKE_JOBS=4).
CC ?= cc
ARM_CC ?= arm-none-eabi-gcc
ARM_LD ?= arm-none-eabi-ld
SIZE ?= arm-none-eabi-size
CFLAGS ?= -std=c99 -Wall -Wextra -Werror -O2 -g
SAN ?= -fsanitize=address,undefined -fno-sanitize-recover=all
INC := -Iinclude -I../wpu-runtime/include
SRC := src/wpu_gfx_core.c
TEST := test/test_wpu_gfx.c
BIN := test/test_wpu_gfx
RAM_PROBE := test/arm_ram_probe.c
RAM_OBJ := test/arm_ram_probe.o.arm
RAM_COMBINED := test/arm_ram_combined.o.arm
LAYOUT := test/ctx_layout.c
LAYOUT_BIN := test/ctx_layout

all: test arm-check

test: $(BIN)
	./$(BIN)

$(BIN): $(SRC) $(TEST) include/wpu_gfx_core.h include/wpu_gfx_hal.h
	$(CC) $(CFLAGS) $(SAN) $(INC) $(SRC) $(TEST) -o $(BIN)

# Cortex-M33 compile proof (zero x86-isms) + exact static/arena/stack footprint.
arm-check: src/wpu_gfx_core.o.arm $(RAM_OBJ) $(LAYOUT_BIN)
	@./$(LAYOUT_BIN)
	@if command -v $(ARM_CC) >/dev/null 2>&1; then \
	  echo "ARM Cortex-M33 wpu-gfx core + arena footprint:"; \
	  $(SIZE) src/wpu_gfx_core.o.arm $(RAM_OBJ); \
	  $(ARM_LD) -r -o $(RAM_COMBINED) src/wpu_gfx_core.o.arm $(RAM_OBJ) && \
	  $(SIZE) $(RAM_COMBINED); \
	  echo "worst stack frames (bytes, function):"; \
	  awk -F'\t' '{print $$2, $$1}' src/wpu_gfx_core.o.su | sort -nr | head -5; \
	else echo "arm-none-eabi-gcc unavailable: ARM check SKIPPED"; fi
$(LAYOUT_BIN): $(LAYOUT) include/wpu_gfx_core.h
	$(CC) $(CFLAGS) $(INC) $(LAYOUT) -o $(LAYOUT_BIN)
src/wpu_gfx_core.o.arm: $(SRC) include/wpu_gfx_core.h include/wpu_gfx_hal.h
	@if command -v $(ARM_CC) >/dev/null 2>&1; then \
	  $(ARM_CC) -std=c99 -Wall -Wextra -Werror -O2 -mcpu=cortex-m33 -mthumb \
	    -fstack-usage -fcallgraph-info=su $(INC) -c $(SRC) -o $@ && \
	  $(SIZE) $@; \
	else echo "arm-none-eabi-gcc unavailable: ARM check SKIPPED"; fi
$(RAM_OBJ): $(RAM_PROBE) include/wpu_gfx_core.h
	@if command -v $(ARM_CC) >/dev/null 2>&1; then \
	  $(ARM_CC) -std=c99 -Wall -Wextra -Werror -O2 -mcpu=cortex-m33 -mthumb \
	    $(INC) -c $(RAM_PROBE) -o $@; \
	else echo "arm-none-eabi-gcc unavailable: ARM arena probe SKIPPED"; fi

clean:
	rm -f $(BIN) src/wpu_gfx_core.o.arm src/wpu_gfx_core.o.su src/wpu_gfx_core.o.ci \
	  $(RAM_OBJ) $(RAM_COMBINED) $(LAYOUT_BIN)
.PHONY: all test arm-check clean

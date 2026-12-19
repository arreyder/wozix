# A2-1869/A2-1873 fixed-memory C99 predictor/validator (HOST / MODEL only).
CC ?= gcc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Werror
LDLIBS ?= -lm
B := build

# Cortex-M33 freestanding crosscheck (CROSS-BUILD only; no hardware runs).
CROSS_CC ?= arm-none-eabi-gcc
CROSS_NM ?= arm-none-eabi-nm
CROSS_SIZE ?= arm-none-eabi-size
CROSS_FLAGS = -ffreestanding -Os -mcpu=cortex-m33 -mthumb -fno-exceptions \
              -fstack-usage -Wall -Wextra -Werror -DWP_FREESTANDING

all: $(B)/wpu_predictor $(B)/test_wpu_predictor

$(B):
	mkdir -p $(B)

$(B)/wpu_predictor: wpu_predictor.c wpu_predictor_main.c wpu_predictor.h | $(B)
	$(CC) $(CFLAGS) -o $@ wpu_predictor.c wpu_predictor_main.c $(LDLIBS)

$(B)/test_wpu_predictor: wpu_predictor.c test_wpu_predictor.c wpu_predictor.h | $(B)
	$(CC) $(CFLAGS) -o $@ wpu_predictor.c test_wpu_predictor.c $(LDLIBS)

test: $(B)/test_wpu_predictor
	$(B)/test_wpu_predictor

# Freestanding Cortex-M33 object: zero libc/malloc imports, exact section
# sizes and per-function stack usage.  Reports SKIP (rc 0) when the ARM
# toolchain is unavailable.
crosscheck:
	@command -v $(CROSS_CC) >/dev/null 2>&1 || { \
	    echo "crosscheck: SKIP (arm-none-eabi-gcc not found)"; exit 0; }
	$(CROSS_CC) $(CROSS_FLAGS) -c wpu_predictor.c -o $(B)/wp-cm33.o
	@echo "== cortex-m33 sizes (bytes) =="
	@$(CROSS_SIZE) -A $(B)/wp-cm33.o | grep -E '^\.(text|rodata|data|bss)' | sed 's/^/  /'
	@printf "  total: "; $(CROSS_SIZE) $(B)/wp-cm33.o | sed -n "2p"
	@echo "== libc/malloc imports (must be none) =="
	@bad=`$(CROSS_NM) -u $(B)/wp-cm33.o | awk '{print $$2}' | \
	    grep -E '^(malloc|calloc|realloc|free|printf|snprintf|fopen|fread|fclose|memcpy|memmove|memset|strcmp|strlen|strcpy|qsort|strtod|atoi|opendir|readdir|closedir)$$' || true`; \
	if [ -n "$$bad" ]; then echo "  FAIL: $$bad"; exit 1; fi; \
	echo "  none"
	@echo "== compiler-runtime imports (libgcc EABI helpers, allowed) =="
	@$(CROSS_NM) -u $(B)/wp-cm33.o | awk '{print $$2}' | sed 's/^/  /' | head -20
	@$(CROSS_CC) -nostdlib -nostartfiles -Wl,-e,0 -mcpu=cortex-m33 -mthumb \
	    -o $(B)/wp-cm33.elf $(B)/wp-cm33.o -lgcc
	@echo "== linked with libgcc only: undefined symbols (must be none) =="
	@und=`$(CROSS_NM) -u $(B)/wp-cm33.elf`; \
	if [ -n "$$und" ]; then echo "  FAIL: $$und"; exit 1; fi; echo "  none"
	@printf "  linked elf: "; $(CROSS_SIZE) $(B)/wp-cm33.elf | sed -n "2p"
	@echo "== worst-case stack per function (bytes, from .su) =="
	@sort -t'	' -k2 -n $(B)/wp-cm33.su | tail -6 | sed 's/^/  /'
	@max=`sort -t'	' -k2 -n $(B)/wp-cm33.su | tail -1 | cut -f2`; \
	echo "  max=$$max bytes"; \
	if [ "$$max" -gt 1024 ]; then echo "  FAIL: stack over 1 KiB"; exit 1; fi

clean:
	rm -rf $(B)

.PHONY: all test crosscheck clean

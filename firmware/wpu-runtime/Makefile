# Host build + tests for the wpu_mod_v1 offload runtime/verifier and the
# RP2350 wire-to-runtime bridge (A2-1564).
# C11, no dynamic allocation in loader/verifier/VM/bridge, -Wall -Wextra -Werror.
CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -I../wpu-rp2350/include
ASAN_CFLAGS := $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g

SRC := src/wpu_verify.c src/wpu_vm.c
TEST_SRC := test/test_wpu_runtime.c

RP2350_DIR := ../wpu-rp2350
BRIDGE_SRC := src/wpu_rp2350_bridge.c \
	$(RP2350_DIR)/src/wpu_crc.c $(RP2350_DIR)/src/wpu_ring.c \
	$(RP2350_DIR)/src/wpu_proto.c $(RP2350_DIR)/src/wpu_board_a2pico2.c \
	$(RP2350_DIR)/src/wpu_board_cogs.c
BRIDGE_TEST_SRC := test/test_wpu_bridge.c
BRIDGE_HDRS := include/wpu_rp2350_bridge.h include/wpu_mod.h \
	$(RP2350_DIR)/include/wpu_abi.h $(RP2350_DIR)/include/wpu_bsp.h

.PHONY: all test test-asan clean

all: test

test: build/test_plain build/test_bridge_plain
	./build/test_plain
	./build/test_bridge_plain

build/test_plain: $(SRC) $(TEST_SRC) include/wpu_mod.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(TEST_SRC)

build/test_bridge_plain: $(SRC) $(BRIDGE_SRC) $(BRIDGE_TEST_SRC) $(BRIDGE_HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(BRIDGE_SRC) $(BRIDGE_TEST_SRC)

build/test_asan: $(SRC) $(TEST_SRC) include/wpu_mod.h
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(TEST_SRC)

build/test_bridge_asan: $(SRC) $(BRIDGE_SRC) $(BRIDGE_TEST_SRC) $(BRIDGE_HDRS)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(BRIDGE_SRC) $(BRIDGE_TEST_SRC)

# detect_leaks=0: the sandbox ptrace policy can break leak reporting;
# the runtime itself performs no allocation (see src/).
test-asan: build/test_asan build/test_bridge_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_bridge_asan

clean:
	rm -rf build

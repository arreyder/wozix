# Host build + tests for the A2FPGA passive bus-trace core.
# C11, no dynamic allocation in the capture path, -Wall -Wextra -Werror.
CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -Iinclude
ASAN_CFLAGS := $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g

SRC := src/a2fpga_capture.c src/a2fpga_replay.c
TEST_SRC := test/test_a2fpga_trace.c

.PHONY: all test test-asan clean

all: test

test: build/test_plain
	./build/test_plain

build/test_plain: $(SRC) $(TEST_SRC) include/*.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(TEST_SRC)

build/test_asan: $(SRC) $(TEST_SRC) include/*.h
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(TEST_SRC)

test-asan: build/test_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_asan

clean:
	rm -rf build

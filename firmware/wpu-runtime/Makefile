# Host build + tests for the wpu_mod_v1 offload runtime/verifier.
# C11, no dynamic allocation in loader/verifier/VM, -Wall -Wextra -Werror.
CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -Iinclude
ASAN_CFLAGS := $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g

SRC := src/wpu_verify.c src/wpu_vm.c
TEST_SRC := test/test_wpu_runtime.c

.PHONY: all test test-asan clean

all: test

test: build/test_plain
	./build/test_plain

build/test_plain: $(SRC) $(TEST_SRC) include/wpu_mod.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(TEST_SRC)

build/test_asan: $(SRC) $(TEST_SRC) include/wpu_mod.h
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(TEST_SRC)

# detect_leaks=0: the sandbox ptrace policy can break leak reporting;
# the runtime itself performs no allocation (see src/).
test-asan: build/test_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_asan

clean:
	rm -rf build

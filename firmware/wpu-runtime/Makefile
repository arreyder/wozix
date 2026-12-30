# Host build + tests for the wpu_mod_v1 offload runtime/verifier and the
# RP2350 wire-to-runtime bridge (A2-1564).
# C11, no dynamic allocation in loader/verifier/VM/bridge, -Wall -Wextra -Werror.
CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -I../wpu-rp2350/include
ASAN_CFLAGS := $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -g

SRC := src/wpu_verify.c src/wpu_vm.c
PACK_SRC := src/wpu_pack.c
BENCH_SRC := src/wpu_bench.c
TEST_SRC := test/test_wpu_runtime.c
WORKLOAD_TEST_SRC := test/test_wpu_workloads.c
RT_HOST_SRC := src/wpu_rt_host.c
SUBSTR_NATIVE_SRC := src/wpu_substr_native.c
SUBSTR_TEST_SRC := test/test_wpu_substr.c
SUBSTR_BENCH_HOST_SRC := test/bench_substr_host.c
GEOM_SRC := src/wpu_geom_native.c test/test_wpu_geom.c
GEOM_HDRS := include/wpu_mod.h include/wpu_rt_host.h include/wpu_geom_mod.h \
	include/wpu_geom_ref.h include/wpu_geom_native.h
SUBSTR_HDRS := include/wpu_mod.h include/wpu_rt_host.h \
	include/wpu_substr_mod.h include/wpu_substr_native.h
WORKLOAD_SRCS := $(wildcard workloads/*.wpuasm)
WORKLOAD_IMGS := $(patsubst workloads/%.wpuasm,build/workloads/%.wpu,$(WORKLOAD_SRCS))
WASM := ../../tools/wpuasm.py

RP2350_DIR := ../wpu-rp2350
BRIDGE_SRC := src/wpu_rp2350_bridge.c \
	$(RP2350_DIR)/src/wpu_crc.c $(RP2350_DIR)/src/wpu_ring.c \
	$(RP2350_DIR)/src/wpu_proto.c $(RP2350_DIR)/src/wpu_board_a2pico2.c \
	$(RP2350_DIR)/src/wpu_board_cogs.c \
	$(RP2350_DIR)/src/wpu_board_cogs_open.c
BRIDGE_TEST_SRC := test/test_wpu_bridge.c
BRIDGE_HDRS := include/wpu_rp2350_bridge.h include/wpu_mod.h \
	$(RP2350_DIR)/include/wpu_abi.h $(RP2350_DIR)/include/wpu_bsp.h

.PHONY: all test test-asan bench-substr bench-geom clean

all: test

test: build/test_plain build/test_bridge_plain build/test_workloads build/test_wpu_substr build/test_wpu_geom build/bench_substr_host build/wpu-pack build/wpu-bench $(WORKLOAD_IMGS)
	./build/test_plain
	./build/test_bridge_plain build/workloads
	./build/test_workloads build/workloads
	./build/test_wpu_substr
	./build/test_wpu_geom
	./build/wpu-pack list >/dev/null
	./build/wpu-pack build sum build/pack-sum.wmod >/dev/null
	./build/wpu-pack inspect build/pack-sum.wmod >/dev/null
	./build/wpu-pack bad crc build/pack-bad.wmod >/dev/null
	@if ./build/wpu-pack inspect build/pack-bad.wmod >/dev/null 2>&1; then \
	    echo "wpu-pack: corrupt fixture passed inspect" >&2; exit 1; \
	fi
	./build/wpu-bench --smoke build/workloads

build/test_plain: $(SRC) $(TEST_SRC) include/wpu_mod.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(TEST_SRC)

# A2-1586 workload modules: assemble the wpuasm sources, then run the
# host-reference differential suite against the built images.
build/workloads/%.wpu: workloads/%.wpuasm $(WASM)
	mkdir -p build/workloads
	python3 $(WASM) asm $< -o $@

build/test_workloads: $(SRC) $(WORKLOAD_TEST_SRC) include/wpu_mod.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(WORKLOAD_TEST_SRC)

# A2-3803 dynamic substring-count demo: module builder/verifier/runtime
# host model + native-rp2350 benchmark-only reference tests.
build/test_wpu_substr: $(SRC) $(RT_HOST_SRC) $(SUBSTR_NATIVE_SRC) \
	$(SUBSTR_TEST_SRC) $(SUBSTR_HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -DWPU_RT_BENCH_NATIVE=1 -o $@ $(SRC) \
		$(RT_HOST_SRC) $(SUBSTR_NATIVE_SRC) $(SUBSTR_TEST_SRC)

build/test_wpu_substr_asan: $(SRC) $(RT_HOST_SRC) $(SUBSTR_NATIVE_SRC) \
	$(SUBSTR_TEST_SRC) $(SUBSTR_HDRS)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -DWPU_RT_BENCH_NATIVE=1 -o $@ $(SRC) \
		$(RT_HOST_SRC) $(SUBSTR_NATIVE_SRC) $(SUBSTR_TEST_SRC)

# A2-4098 dynamic wpu_mod_v1 3D geometry module: differential oracle vs
# the wpu_geom_ref.h CPU reference + adversarial runtime faults.
build/test_wpu_geom: $(SRC) $(RT_HOST_SRC) $(GEOM_SRC) $(GEOM_HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(RT_HOST_SRC) $(GEOM_SRC)

build/test_wpu_geom_asan: $(SRC) $(RT_HOST_SRC) $(GEOM_SRC) $(GEOM_HDRS)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(RT_HOST_SRC) $(GEOM_SRC)

build/bench_geom_host: $(SRC) $(RT_HOST_SRC) src/wpu_geom_native.c \
	test/bench_geom_host.c $(GEOM_HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(RT_HOST_SRC) src/wpu_geom_native.c \
		test/bench_geom_host.c

build/bench_substr_host: $(SRC) $(RT_HOST_SRC) $(SUBSTR_NATIVE_SRC) \
	$(SUBSTR_BENCH_HOST_SRC) $(SUBSTR_HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -DWPU_RT_BENCH_NATIVE=1 -o $@ $(SRC) \
		$(RT_HOST_SRC) $(SUBSTR_NATIVE_SRC) $(SUBSTR_BENCH_HOST_SRC)

# A2-1596/97: reference .wmod packer/inspector and wire/gas bench (host CLI).
build/wpu-pack: $(PACK_SRC) $(SRC) include/wpu_mod.h include/wpu_refmod.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(PACK_SRC)

build/wpu-bench: $(BENCH_SRC) $(SRC) include/wpu_mod.h include/wpu_refmod.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(BENCH_SRC)

build/wpu-bench-asan: $(BENCH_SRC) $(SRC) include/wpu_mod.h include/wpu_refmod.h
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(BENCH_SRC)

build/wpu-bridge-bench: test/bench_bridge_3way.c $(SRC) $(BRIDGE_SRC) $(BRIDGE_HDRS) include/wpu_refmod.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(BRIDGE_SRC) test/bench_bridge_3way.c

build/test_bridge_plain: $(SRC) $(BRIDGE_SRC) $(BRIDGE_TEST_SRC) $(BRIDGE_HDRS)
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) $(BRIDGE_SRC) $(BRIDGE_TEST_SRC)

build/test_asan: $(SRC) $(TEST_SRC) include/wpu_mod.h
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(TEST_SRC)

build/test_workloads_asan: $(SRC) $(WORKLOAD_TEST_SRC) include/wpu_mod.h
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(WORKLOAD_TEST_SRC)

build/test_bridge_asan: $(SRC) $(BRIDGE_SRC) $(BRIDGE_TEST_SRC) $(BRIDGE_HDRS)
	mkdir -p build
	$(CC) $(ASAN_CFLAGS) -o $@ $(SRC) $(BRIDGE_SRC) $(BRIDGE_TEST_SRC)

# detect_leaks=0: the sandbox ptrace policy can break leak reporting;
# the runtime itself performs no allocation (see src/).
test-asan: build/test_asan build/test_bridge_asan build/test_workloads_asan \
	build/test_wpu_substr_asan build/test_wpu_geom_asan build/wpu-bench-asan \
	$(WORKLOAD_IMGS)
	ASAN_OPTIONS=detect_leaks=0 ./build/test_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_bridge_asan build/workloads
	ASAN_OPTIONS=detect_leaks=0 ./build/test_workloads_asan build/workloads
	ASAN_OPTIONS=detect_leaks=0 ./build/test_wpu_substr_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/test_wpu_geom_asan
	ASAN_OPTIONS=detect_leaks=0 ./build/wpu-bench-asan --smoke build/workloads

bench-substr: build/bench_substr_host
	python3 -I -B test/bench_substr_3way.py --reps 5

bench-geom:
	python3 -I -B test/bench_geom_3way.py

clean:
	rm -rf build

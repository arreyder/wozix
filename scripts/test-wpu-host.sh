#!/bin/bash
# A2-1650: SDK wpu_offload HOST tests, plain + ASan/UBSan (run x2 by handback).
set -eu
cd "$(dirname "$0")/.."
CFLAGS="-std=c99 -Wall -Wextra -Werror -DWPU_HOST_TEST -Isdk/maux/include -Ifirmware/wpu-rp2350"
SRC="sdk/maux/common/wpu_offload.c sdk/maux/common/offload.c sdk/maux/common/hwcap.c firmware/wpu-rp2350/wpu_mmio.c firmware/wpu-rp2350/wpu_predict.c sdk/maux/common/test/wpu_host_test.c"
cc $CFLAGS $SRC -o "${TMPDIR:-/tmp}"/wpu_host_test
"${TMPDIR:-/tmp}"/wpu_host_test
cc $CFLAGS -fsanitize=address,undefined $SRC -o "${TMPDIR:-/tmp}"/wpu_host_test_asan
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 "${TMPDIR:-/tmp}"/wpu_host_test_asan

echo "== WPU pico cross-build SKIP contract (A2-1824) =="
# No SDK: the Makefile must emit an explicit WPU-PICO-SKIP "not
# qualified" verdict (host CI stays green), while pico-check fails loudly
# so a bench/qualification run can never read the skip as success.
pico_out=$(env -u PICO_SDK_PATH make -C firmware/wpu-rp2350 pico 2>&1)
echo "$pico_out" | grep -q "WPU-PICO-SKIP: .*not qualified" || {
    echo "pico SKIP verdict missing" >&2; exit 1; }
if env -u PICO_SDK_PATH make -C firmware/wpu-rp2350 pico-check >/dev/null 2>&1; then
    echo "pico-check unexpectedly passed without PICO_SDK_PATH" >&2; exit 1
fi
grep -q "WPU-PICO-SKIP" firmware/wpu-rp2350/pico/CMakeLists.txt || {
    echo "CMakeLists WPU-PICO-SKIP token missing" >&2; exit 1; }
echo "pico SKIP contract: PASS"

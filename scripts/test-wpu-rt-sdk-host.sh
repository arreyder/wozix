#!/bin/bash
# A2-3984: wpu_rt SDK HOST tests against the real wpu_rt_host register
# model, plain + ASan/UBSan.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d "${TMPDIR:-/tmp}/wpu-rt-sdk-host.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
CFLAGS="-std=c99 -Wall -Wextra -Werror -DWPU_RT_HOST_TEST -DWPU_S1_HOST_TEST -Ifirmware/wpu-runtime/include -idirafter sdk/maux/include"
SRC="sdk/maux/common/offload.c sdk/maux/common/wpu_rt.c sdk/maux/common/cogs_lease.c sdk/maux/common/wpu_slot1_stream.c firmware/wpu-runtime/src/wpu_rt_host.c firmware/wpu-runtime/src/wpu_verify.c firmware/wpu-runtime/src/wpu_vm.c tests/host/wpu_rt_sdk_host_test.c"
cc $CFLAGS $SRC -o "$tmp/wpu_rt_sdk_host_test"
"$tmp/wpu_rt_sdk_host_test"
cc $CFLAGS -fsanitize=address,undefined $SRC -o "$tmp/wpu_rt_sdk_host_test_asan"
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 "$tmp/wpu_rt_sdk_host_test_asan"

#!/bin/bash
# A2-1653: wpu_svc HOST differential tests, plain + ASan/UBSan.
set -eu
cd "$(dirname "$0")/.."
CFLAGS="-std=c99 -Wall -Wextra -Werror -DWPU_HOST_TEST -Isdk/maux/include -Ifirmware/wpu-rp2350"
SRC="sdk/maux/common/wpu_offload.c sdk/maux/common/offload.c sdk/maux/common/wpu_svc.c sdk/maux/common/hwcap.c firmware/wpu-rp2350/wpu_mmio.c firmware/wpu-rp2350/wpu_predict.c sdk/maux/common/test/wpu_svc_host_test.c"
cc $CFLAGS $SRC -o "${TMPDIR:-/tmp}"/wpu_svc_host_test
"${TMPDIR:-/tmp}"/wpu_svc_host_test
cc $CFLAGS -fsanitize=address,undefined $SRC -o "${TMPDIR:-/tmp}"/wpu_svc_host_test_asan
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 "${TMPDIR:-/tmp}"/wpu_svc_host_test_asan

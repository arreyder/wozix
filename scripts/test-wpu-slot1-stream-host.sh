#!/bin/bash
# A2-3696/A2-3706: wpu_slot1_stream HOST tests, plain + ASan/UBSan.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d "${TMPDIR:-/tmp}/wpu-slot1-stream-host.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
CFLAGS="-std=c99 -Wall -Wextra -Werror -DWPU_HOST_TEST -DWPU_S1_HOST_TEST -idirafter sdk/maux/include"
SRC="sdk/maux/common/wpu_offload.c sdk/maux/common/offload.c sdk/maux/common/wpu_svc.c sdk/maux/common/hwcap.c sdk/maux/common/cogs_lease.c sdk/maux/common/wpu_slot1_stream.c sdk/maux/common/test/wpu_slot1_stream_host_test.c"
cc $CFLAGS -Wl,--wrap=lseek $SRC -o "$tmp/wpu_slot1_stream_host_test"
"$tmp/wpu_slot1_stream_host_test"
cc $CFLAGS -fsanitize=address,undefined -Wl,--wrap=lseek $SRC -o "$tmp/wpu_slot1_stream_host_test_asan"
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 "$tmp/wpu_slot1_stream_host_test_asan"

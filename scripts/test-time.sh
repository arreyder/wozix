#!/bin/sh
# A2-1645 host unit tests: /bin/time core + the global WOZIX_NO_OFFLOAD
# switch, plain and ASan/UBSan.  No SDK link, no guest, no ROMs:
#
#   apps/maux/time_host_test.c          -- tick->cs, wrap, render (time_core.h)
#   sdk/maux/common/test/offload_host_test.c + common/offload.c
#
# Run from anywhere; exit 0 iff every arm passes.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build

CC="gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L"

echo "== time core (plain) =="
$CC -I apps/maux apps/maux/time_host_test.c -o build/time_host_test
build/time_host_test

echo "== offload switch (plain) =="
$CC -I sdk/maux/include \
    sdk/maux/common/test/offload_host_test.c sdk/maux/common/offload.c \
    -o build/offload_host_test
build/offload_host_test

SAN="-fsanitize=address,undefined -fno-omit-frame-pointer -g"

echo "== time core (ASan/UBSan) =="
$CC $SAN -I apps/maux apps/maux/time_host_test.c -o build/time_host_test_asan
build/time_host_test_asan

echo "== offload switch (ASan/UBSan) =="
$CC $SAN -I sdk/maux/include \
    sdk/maux/common/test/offload_host_test.c sdk/maux/common/offload.c \
    -o build/offload_host_test_asan
build/offload_host_test_asan

echo "test-time: PASS (plain + ASan/UBSan)"

#!/bin/sh
# A2-1670 host unit tests for /bin/wpupred: CLI parsing, the bench
# pattern, whole/chunked file CRC32, hardware-window and software
# fallback equivalence. Plain and ASan/UBSan; no SDK link, no guest, no
# ROMs:
#
#   apps/maux/wpupred_host_test.c        -- core (wpupred_core.h)
#   firmware/wpu-e2e/src/wpu_e2e_client.c -- the portable client
#
# Run from anywhere; exit 0 iff every arm passes.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build

CC="gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L"
INC="-I apps/maux -I firmware/wpu-e2e/include"
SRC="apps/maux/wpupred_host_test.c firmware/wpu-e2e/src/wpu_e2e_client.c"

echo "== wpupred core (plain) =="
$CC $INC $SRC -o build/wpupred_host_test
build/wpupred_host_test

SAN="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
echo "== wpupred core (ASan/UBSan) =="
$CC $SAN $INC $SRC -o build/wpupred_host_test_asan
build/wpupred_host_test_asan

echo "test-wpupred: PASS (plain + ASan/UBSan)"

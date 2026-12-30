#!/bin/sh
# A2-1076 HOST test: pkg.c local + remote/static-repo behaviour under
# ASan/UBSan. Builds the original host test and the remote-repo test
# (loopback HTTP mock server in-process via fork) and runs both.
set -eu
cd "$(dirname "$0")/.."

CC=${CC:-cc}
SAN="-std=c99 -Wall -Wextra -g -fsanitize=address,undefined -fno-sanitize-recover=all"
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT INT TERM

echo "== pkg local host test (ASan/UBSan) =="
# shellcheck disable=SC2086
$CC $SAN -o "$OUT/pkg_host_test" apps/maux/pkg_host_test.c
"$OUT/pkg_host_test"

echo "== pkg remote/repo host test (ASan/UBSan, loopback HTTP) =="
# shellcheck disable=SC2086
$CC $SAN -o "$OUT/pkg_remote_host_test" apps/maux/pkg_remote_host_test.c
"$OUT/pkg_remote_host_test"

echo "== pkg Slot-1 WPU streaming host test (A2-3774, ASan/UBSan) =="
# shellcheck disable=SC2086
$CC $SAN -std=c99 -Wall -Wextra -Wno-unused-function -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -idirafter sdk/maux/include \
    -DPKG_WPU_HOST_TEST -DWPU_HOST_TEST -DWPU_S1_HOST_TEST \
    -o "$OUT/pkg_slot1_host_test" \
    apps/maux/pkg_slot1_host_test.c \
    sdk/maux/common/cogs_lease.c \
    sdk/maux/common/wpu_slot1_stream.c \
    sdk/maux/common/offload.c
"$OUT/pkg_slot1_host_test"

echo "test-pkg-remote: PASS"

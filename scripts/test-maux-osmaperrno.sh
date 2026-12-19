#!/bin/sh
# A2-595: host test for the ProDOS/maux -> errno mapping
# (sdk/maux/common/osmaperrno.c), including the M7 VFS gap codes $EC-$EF.
# HOST only: compiles the shipped file with the host compiler against the SDK
# headers and runs it. No MAME, no emulator.
#
# Usage: scripts/test-maux-osmaperrno.sh   (run from anywhere)
set -eu
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$REPO_ROOT"
OUT=$(mktemp "${TMPDIR:-/tmp}/osmaperrno-host.XXXXXX")
trap 'rm -f "$OUT"' EXIT INT TERM

cc -std=c99 -Wall -Wextra -O0 \
    -I sdk/maux/include -I sdk/maux/common \
    -o "$OUT" sdk/maux/common/osmaperrno_host_test.c sdk/maux/common/osmaperrno.c
"$OUT"

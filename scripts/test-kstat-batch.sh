#!/bin/sh
# A2-1103: host regression for the SYS_KSTAT op-2 batched scan.
#
# HOST only, no MAME: compiles the shipped kstat wrapper against the SDK
# headers (ASan/UBSan) and checks the parm encoding, the live() bit layout
# and the kernel's shift-loop order; then drives the real iotop.c main path
# over scripted data with the op-2 mask and with the pre-0023 op-1 fallback
# (both must print identical bytes).
#
# Usage: scripts/test-kstat-batch.sh   (run from anywhere)
set -eu
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$REPO_ROOT"
OUT=$(mktemp "${TMPDIR:-/tmp}/kstat-batch.XXXXXX")
trap 'rm -f "$OUT" "$OUT.iotop"' EXIT INT TERM

echo "== kstat op-2 wrapper + mask contract (gcc, ASan/UBSan) =="
# kstat.c's pointer->16-bit parm casts warn on a 64-bit host by design
# (the target ABI is 16-bit), so no -Werror here -- same as the other
# SDK host tests.
gcc -std=c99 -Wall -Wextra -O1 -fsanitize=address,undefined \
    -I sdk/maux/include -I sdk/maux/common \
    -o "$OUT" sdk/maux/common/kstat_host_test.c sdk/maux/common/kstat.c
"$OUT"

echo "== iotop main path: op-2 mask and the op-1 fallback =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -D_POSIX_C_SOURCE=200809L -DIOTOP_TEST_MAIN \
    -I apps/maux/test-double -I apps/maux \
    -o "$OUT.iotop" apps/maux/obs_iotop_main_test.c apps/maux/iotop.c
"$OUT.iotop"

echo "test-kstat-batch: PASS"

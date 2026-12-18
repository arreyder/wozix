#!/usr/bin/env bash
# A2-1550/A2-1575 HOST tests for a2mux. 0 MAME.
#
#   a2mux_host_test           the pure core: prefix state machine, window
#                             bookkeeping, redraw tail, session record
#                             codec, attach-handshake DFA.
#   a2mux_loopback_host_test  the real server/client relay (a2mux.c built
#                             for the host with a Unix-socket control
#                             channel): create, I/O, ^A c/n/0, ^A d
#                             detach, ls, reattach redraw, abrupt EOF,
#                             stale pruning, teardown, fd/child leaks.
#
# Both run plain and under ASan+UBSan.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p "$ROOT/build"
export CCACHE_DISABLE=1

SESSDIR=/tmp/a2mux-lb
CFLAGS_COMMON="-I apps/maux"
LOOPBACK_DEFS="-DA2MUX_HOST -DA2MUX_NO_MAIN -DA2MUX_SESS_DIR=\"/tmp/a2mux-lb\""
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer -g"

build_run() {
    local out=$1; shift
    gcc "$@" -o "$out"
    "$out"
}

echo "== a2mux_host_test (plain) =="
build_run "$ROOT/build/a2mux_host_test" -std=c99 -Wall -Wextra -Werror -O2 \
    $CFLAGS_COMMON apps/maux/a2mux_host_test.c

echo "== a2mux_host_test (ASan+UBSan) =="
build_run "$ROOT/build/a2mux_host_test.san" -std=c99 -Wall -Wextra -Werror -O1 \
    $SAN $CFLAGS_COMMON apps/maux/a2mux_host_test.c

echo "== a2mux_loopback_host_test (plain) =="
build_run "$ROOT/build/a2mux_loopback_host_test" -std=gnu99 -Wall -Wextra -Werror -Wno-unused-result -O2 \
    $CFLAGS_COMMON $LOOPBACK_DEFS \
    apps/maux/a2mux.c apps/maux/a2mux_loopback_host_test.c

echo "== a2mux_loopback_host_test (ASan+UBSan) =="
build_run "$ROOT/build/a2mux_loopback_host_test.san" -std=gnu99 -Wall -Wextra -Werror -Wno-unused-result -O1 \
    $SAN $CFLAGS_COMMON $LOOPBACK_DEFS \
    apps/maux/a2mux.c apps/maux/a2mux_loopback_host_test.c

rm -rf "$SESSDIR"
echo "test-a2mux-host: PASS (0 MAME)"

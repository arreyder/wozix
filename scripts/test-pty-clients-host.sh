#!/usr/bin/env bash
# A2-1383 HOST tests for the PTY clients (inetd telnet, a2xterm,
# getty -P): pty_open_any allocation/exhaustion over the real SDK
# pty.c (mock open/close) and the pty_relay_core wire<->master
# discipline (^C/^D plain, CRLF fold, raw pass-through). 0 MAME.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
BIN="$ROOT/build/pty_relay_host_test"
mkdir -p "$ROOT/build"
export CCACHE_DISABLE=1
gcc -std=c99 -Wall -Wextra -O2 -I sdk/maux/include \
    -Dclose=pty_mock_close -c sdk/maux/common/pty.c -o "$ROOT/build/pty_sdk_mock.o"
gcc -std=c99 -Wall -Wextra -Werror -O2 \
    apps/maux/pty_relay_host_test.c "$ROOT/build/pty_sdk_mock.o" -o "$BIN"
"$BIN"
echo "test-pty-clients-host: PASS (0 MAME)"

#!/bin/sh
# A2-678: host test for the net.c reply-offset contract shared by net_ping.c
# and net_resolve.c. HOST only: compiles the SHIPPED SDK files with the host
# compiler against a fake maux_net_reply() with net.c:440's exact semantics
# (it strips StSuccess). No MAME, no emulator.
#
# Usage: scripts/test-maux-net-reply.sh   (run from anywhere)
set -eu
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$REPO_ROOT"
OUT=$(mktemp "${TMPDIR:-/tmp}/net-reply-host.XXXXXX")
trap 'rm -f "$OUT"' EXIT INT TERM

cc -std=c99 -Wall -Wextra -Werror -O2 \
    -I sdk/maux/include -I sdk/maux/common \
    -o "$OUT" sdk/maux/common/net_reply_host_test.c \
    sdk/maux/common/net_ping.c sdk/maux/common/net_resolve.c
"$OUT"

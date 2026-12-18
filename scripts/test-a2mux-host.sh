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

SESSDIR="${TMPDIR:-/tmp}/a2mux-lb"   # A2-1698: honour $TMPDIR
CFLAGS_COMMON="-I apps/maux"
LOOPBACK_DEFS="-DA2MUX_HOST -DA2MUX_NO_MAIN -DA2MUX_SESS_DIR=\"$SESSDIR\""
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

# A2-1604/1611: /bin/a2mux $BE00 headroom guard.  The LC-overlaid build must
# keep >= 7000 B spare below $BE00 (A2-1611 raised the floor from 4096 B).
# Skipped with a note when the guest ELF has not been built in this worktree.
NM="$ROOT/toolchains/.install/llvm-mos-repaired/bin/llvm-nm"
ELF="$ROOT/build/bin/maux-llvm/a2mux.bin.elf"
if [ -x "$NM" ] && [ -f "$ELF" ]; then
    hs=$("$NM" "$ELF" 2>/dev/null | awk '$3=="__heap_start"{print $1}')
    if [ -n "$hs" ]; then
        margin=$(( 0xbe00 - 0x$hs ))
        echo "a2mux __heap_start=\$$hs  \$BE00 margin=${margin} B"
        if [ "$margin" -lt 7000 ]; then
            echo "test-a2mux-host: FAIL /bin/a2mux \$BE00 margin ${margin} B < 7000 B" >&2
            exit 1
        fi
        echo "  ok   \$BE00 margin >= 7000 B"
    else
        echo "test-a2mux-host: note no __heap_start in $ELF; \$BE00 guard skipped" >&2
    fi
else
    echo "test-a2mux-host: note $ELF not built; \$BE00 guard skipped" >&2
fi

rm -rf "$SESSDIR"
echo "test-a2mux-host: PASS (0 MAME)"

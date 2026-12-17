#!/usr/bin/env bash
# A2-1293 inetd telnet bridge host simulation (A2-1531: abrupt
# disconnect teardown + second session, and the chip re-listen retry).
#
#   scripts/test-maux-inetd-bridge-host.sh            fixed-tree gate:
#       build inetd_bridge_host_test and require --expect streaming
#       against etc/inetd.conf, then the A2-1531 --expect reconnect
#       (abrupt close: serve() returns, the child is signalled and
#       reaped, a second session relays) and --expect relisten unit
#       (a chip socket still settling is retried, bounded). 0 MAME.
#   scripts/test-maux-inetd-bridge-host.sh --repro    additionally:
#       --expect broken against the pre-fix conf from the base commit
#       (reproduces the real-silicon no-prompt failure), and --expect
#       hang against the pre-fix apps/maux/inetd.c (before A2-1531 the
#       abrupt close left serve() stuck in waitpid and the child alive).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

BASE=${A2_INETD_BRIDGE_BASE:-477346617e5d9216a222167de2cbffbabcae7ba8}
REACCESS_BASE=${A2_INETD_REACCESS_BASE:-9300655f}
BIN="$ROOT/build/inetd_bridge_host_test"
MARKER="$ROOT/build/inetd-bridge-marker"
CHILD_PID="$ROOT/build/inetd-bridge-child-pid"
REPRO=0
for arg in "$@"; do
    case "$arg" in
        --repro) REPRO=1 ;;
        -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
        *) echo "test-maux-inetd-bridge-host: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

echo "== build (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
mkdir -p "$ROOT/build"
gcc -std=c99 -Wall -Wextra -Werror -O2 \
    -I "$ROOT/apps/maux/test-double/inetd" \
    "$ROOT/apps/maux/inetd_bridge_host_test.c" -o "$BIN"

echo "== fixed tree: --expect streaming against etc/inetd.conf =="
rm -f "$MARKER"
A2_BRIDGE_MARKER="$MARKER" "$BIN" --expect streaming --conf "$ROOT/etc/inetd.conf"

echo "== fixed tree: --expect reconnect (abrupt close, then session 2) =="
rm -f "$MARKER" "$CHILD_PID"
A2_BRIDGE_MARKER="$MARKER" A2_BRIDGE_CHILD_PID="$CHILD_PID" A2_BRIDGE_STUBBORN=1 \
    "$BIN" --expect reconnect --conf "$ROOT/etc/inetd.conf"

echo "== fixed tree: --expect relisten (bounded chip retry) =="
A2_BRIDGE_CHILD_PID="$CHILD_PID" "$BIN" --expect relisten --conf "$ROOT/etc/inetd.conf"

if ((REPRO)); then
    echo "== pre-fix conf ($BASE): --expect broken =="
    PREFIX_CONF="$ROOT/build/inetd-prefix.conf"
    git show "$BASE:etc/inetd.conf" > "$PREFIX_CONF"
    rm -f "$MARKER"
    A2_BRIDGE_MARKER="$MARKER" "$BIN" --expect broken --conf "$PREFIX_CONF"

    echo "== pre-fix inetd.c ($REACCESS_BASE): --expect hang =="
    PREFIX_SRC="$ROOT/build/inetd-prefix.c"
    git show "$REACCESS_BASE:apps/maux/inetd.c" > "$PREFIX_SRC"
    gcc -std=c99 -Wall -Wextra -Werror -O2 -DA2_1531_PRE_FIX=1 \
        -I "$ROOT/apps/maux/test-double/inetd" -I "$ROOT/apps/maux" \
        -DINETD_SRC="\"$PREFIX_SRC\"" \
        "$ROOT/apps/maux/inetd_bridge_host_test.c" -o "$BIN.prefix"
    rm -f "$MARKER" "$CHILD_PID"
    A2_BRIDGE_MARKER="$MARKER" A2_BRIDGE_CHILD_PID="$CHILD_PID" A2_BRIDGE_STUBBORN=1 \
        "$BIN.prefix" --expect hang --conf "$ROOT/etc/inetd.conf"
fi

echo "test-maux-inetd-bridge-host: PASS (0 MAME)"

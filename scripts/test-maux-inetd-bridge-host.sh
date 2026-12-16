#!/usr/bin/env bash
# A2-1293 inetd telnet bridge host simulation.
#
#   scripts/test-maux-inetd-bridge-host.sh            fixed-tree gate:
#       build inetd_bridge_host_test and require --expect streaming against
#       etc/inetd.conf (0 MAME, 0 guest bytes).
#   scripts/test-maux-inetd-bridge-host.sh --repro    additionally run
#       --expect broken against the pre-fix conf from the base commit, to
#       reproduce the real-silicon failure (no prompt, no output, command
#       only runs at client EOF).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

BASE=${A2_INETD_BRIDGE_BASE:-477346617e5d9216a222167de2cbffbabcae7ba8}
BIN="$ROOT/build/inetd_bridge_host_test"
MARKER="$ROOT/build/inetd-bridge-marker"
REPRO=0
for arg in "$@"; do
    case "$arg" in
        --repro) REPRO=1 ;;
        -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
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

if ((REPRO)); then
    echo "== pre-fix conf ($BASE): --expect broken =="
    PREFIX_CONF="$ROOT/build/inetd-prefix.conf"
    git show "$BASE:etc/inetd.conf" > "$PREFIX_CONF"
    rm -f "$MARKER"
    A2_BRIDGE_MARKER="$MARKER" "$BIN" --expect broken --conf "$PREFIX_CONF"
fi

echo "test-maux-inetd-bridge-host: PASS (0 MAME)"

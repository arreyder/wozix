#!/usr/bin/env bash
# A2-1293 inetd telnet bridge host simulation (A2-1531: abrupt
# disconnect teardown + second session, and the chip re-listen retry).
#
#   scripts/test-maux-inetd-bridge-host.sh            fixed-tree gate:
#       build inetd_bridge_host_test and require --expect streaming
#       against etc/inetd.conf, then the A2-1531 --expect reconnect
#       (abrupt close: ev_run() returns, the child is signalled and
#       reaped, a second session relays) and --expect relisten unit
#       (a chip socket still settling is retried, bounded). 0 MAME.
#   A2-1533 adds the wire-decode cases: NVT CR LF / CR NUL (split across
#   writes too) reach the child as one clean LF-terminated line, and rapid
#   multi-line typeahead is delivered as two in-order lines.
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
BURST_COUNTS=""
cleanup_burst_counts() {
    if [ -n "${BURST_COUNTS:-}" ]; then
        rm -f "$BURST_COUNTS"
    fi
}
trap cleanup_burst_counts EXIT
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

echo "== A2-4052: quiet cadence ceiling + timer-gated dual-session admission =="
"$BIN" --expect cadence

echo "== fixed tree: --expect streaming against etc/inetd.conf =="
rm -f "$MARKER"
A2_BRIDGE_MARKER="$MARKER" "$BIN" --expect streaming --conf "$ROOT/etc/inetd.conf"

echo "== fixed tree: --expect reconnect (abrupt close, then session 2) =="
rm -f "$MARKER" "$CHILD_PID"
A2_BRIDGE_MARKER="$MARKER" A2_BRIDGE_CHILD_PID="$CHILD_PID" A2_BRIDGE_STUBBORN=1 \
    "$BIN" --expect reconnect --conf "$ROOT/etc/inetd.conf"

echo "== fixed tree: --expect relisten (bounded chip retry) =="
A2_BRIDGE_CHILD_PID="$CHILD_PID" "$BIN" --expect relisten --conf "$ROOT/etc/inetd.conf"

echo "== A2-2965: TX batching ratchet (counting net_write, 250-line burst) =="
# A2-4215: per-run mktemp avoids parallel job collisions; the C harness
# waits/reaps the bridge PID and atomically renames the verdict before
# returning, so this foreground command reads a complete file.
BURST_COUNTS=$(mktemp "$ROOT/build/inetd-burst.XXXXXX")
A2_BRIDGE_BURST=1 A2_BRIDGE_COUNTS="$BURST_COUNTS" \
    "$BIN" --expect burst --conf "$ROOT/etc/inetd.conf"
rm -f "$BURST_COUNTS"
BURST_COUNTS=""

echo "== A2-3260: full-duplex fairness under continuous child output =="
for mode in fairness fairness-raw; do
    rm -f "$MARKER"
    A2_BRIDGE_MARKER="$MARKER" timeout 60 "$BIN" --expect "$mode" --conf "$ROOT/etc/inetd.conf"
done

echo "== A2-3623: child output that queues nothing cannot hold the loop =="
"$BIN" --expect nulcap --conf "$ROOT/etc/inetd.conf"

echo "== A2-3525: child EOF waits for TX across >500 ms net_write stall =="
A2_BRIDGE_NW_STALL_MS=700 A2_BRIDGE_NW_STALL_FIRST=1 \
    "$BIN" --expect drain-stall --conf "$ROOT/etc/inetd.conf"

echo "== A2-3716: blank lines / consecutive LF expand to CRLF CRLF =="
"$BIN" --expect blank-lines --conf "$ROOT/etc/inetd.conf"

echo "== A2-3525: silent child backpressure >30 s simulated =="
HOLD_START="$ROOT/build/inetd-hold-start"
rm -f "$HOLD_START"
A2_BRIDGE_CLOCK_SCALE=60 A2_BRIDGE_HOLD_START="$HOLD_START" A2_BRIDGE_HOLD_MS=1500 \
    "$BIN" --expect backpressure --conf "$ROOT/etc/inetd.conf"

echo "== A2-3525: output keeps flowing while input is backpressured =="
rm -f "$HOLD_START" "$ROOT/build/inetd-hold-go"
A2_BRIDGE_CLOCK_SCALE=60 A2_BRIDGE_HOLD_START="$HOLD_START" \
    A2_BRIDGE_GO="$ROOT/build/inetd-hold-go" \
    timeout 60 "$BIN" --expect duplex --conf "$ROOT/etc/inetd.conf"

echo "== A2-3525: timerless single-session VBL-bounded poll =="
rm -f "$MARKER"
A2_BRIDGE_MARKER="$MARKER" A2_BRIDGE_TIMERLESS=1 \
    "$BIN" --expect streaming --conf "$ROOT/etc/inetd.conf"

echo "== A2-1533: NVT byte decode (child's exact stdin) =="
bytes_case() { # name input split
    local dump="$ROOT/build/inetd-bytes-$1.dump"
    rm -f "$dump"
    A2_BRIDGE_IN="$2" A2_BRIDGE_DUMP="$dump" A2_BRIDGE_SPLIT="${3:-1}" \
        "$BIN" --expect bytes --conf "$ROOT/etc/inetd.conf" >"$ROOT/build/inetd-bytes-$1.log"
    if ! cmp -s "$ROOT/build/inetd-bytes-$1.expected" "$dump"; then
        echo "test-maux-inetd-bridge-host: FAIL $1 (got $(od -An -tx1 "$dump" 2>/dev/null | tr -d '\n'), want $(od -An -tx1 "$ROOT/build/inetd-bytes-$1.expected" | tr -d '\n'))"
        exit 1
    fi
    echo "  ok: $1"
}
printf 'uname -a\r\n' > "$ROOT/build/inetd-bytes-crlf.in"
printf 'uname -a\n'   > "$ROOT/build/inetd-bytes-crlf.expected"
bytes_case crlf "$ROOT/build/inetd-bytes-crlf.in"
printf 'uname -a\r\0' > "$ROOT/build/inetd-bytes-crnul.in"
printf 'uname -a\n'   > "$ROOT/build/inetd-bytes-crnul.expected"
bytes_case crnul "$ROOT/build/inetd-bytes-crnul.in"
printf 'uname -a\n' > "$ROOT/build/inetd-bytes-crlf-split.expected"
bytes_case crlf-split "$ROOT/build/inetd-bytes-crlf.in" 2
printf 'uname -a\n' > "$ROOT/build/inetd-bytes-crnul-split.expected"
bytes_case crnul-split "$ROOT/build/inetd-bytes-crnul.in" 2
printf 'cd home\r\nls\r\n' > "$ROOT/build/inetd-bytes-typeahead.in"
printf 'cd home\nls\n'       > "$ROOT/build/inetd-bytes-typeahead.expected"
bytes_case typeahead "$ROOT/build/inetd-bytes-typeahead.in"
printf 'cd home\nls\n' > "$ROOT/build/inetd-bytes-typeahead-split.expected"
bytes_case typeahead-split "$ROOT/build/inetd-bytes-typeahead.in" 2

echo "== A2-1533: rapid typeahead lines execute in order =="
lines_case() { # name split
    local lf="$ROOT/build/inetd-lines-$1.txt"
    rm -f "$lf"
    A2_BRIDGE_IN="$ROOT/build/inetd-bytes-typeahead.in" A2_BRIDGE_LINES="$lf" \
        A2_BRIDGE_SPLIT="$2" "$BIN" --expect bytes --conf "$ROOT/etc/inetd.conf" >"$ROOT/build/inetd-lines-$1.log"
    if ! cmp -s "$ROOT/build/inetd-lines-$1.expected" "$lf"; then
        echo "test-maux-inetd-bridge-host: FAIL lines-$1 (got $(tr '\n' '|' < "$lf"), want $(tr '\n' '|' < "$ROOT/build/inetd-lines-$1.expected"))"
        exit 1
    fi
    echo "  ok: lines-$1"
}
printf 'cd home\nls\n' > "$ROOT/build/inetd-lines-one.expected"
lines_case one 1
printf 'cd home\nls\n' > "$ROOT/build/inetd-lines-split.expected"
lines_case split 2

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

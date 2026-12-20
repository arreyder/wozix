#!/bin/sh
# KNOWN-GOOD: the A2-2080 pattern used by test-wpuctl-host.sh.
set -eu
ulimit -c 0
S=$(mktemp -d "${TMPDIR:-/tmp}/a2-fixture.XXXXXX")
child=""
cleanup() {
    if [ -n "$child" ]; then kill "$child" 2>/dev/null || true; fi
    rm -rf "$S"
}
trap 'cleanup' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP
TMPDIR=$S
export TMPDIR
d=$(mktemp -d)
echo data > "$d/x"
ls "$(mktemp -d)" >/dev/null
if [ "${A2_FIXTURE_SLEEP:-0}" = 1 ]; then
    echo ready
    sleep 30 &
    child=$!
    wait "$child" || true
fi
if [ "${A2_FIXTURE_FAIL:-0}" = 1 ]; then exit 1; fi
exit 0

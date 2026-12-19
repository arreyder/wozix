#!/bin/sh
# KNOWN-GOOD: the A2-2080 pattern used by test-wpuctl-host.sh.
set -eu
ulimit -c 0
S=$(mktemp -d "${TMPDIR:-/tmp}/a2-fixture.XXXXXX")
trap 'rm -rf "$S"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP
TMPDIR=$S
export TMPDIR
d=$(mktemp -d)
echo data > "$d/x"
ls "$(mktemp -d)" >/dev/null
[ "${A2_FIXTURE_SLEEP:-0}" = 1 ] && { echo ready; sleep 30 & wait; }
[ "${A2_FIXTURE_FAIL:-0}" = 1 ] && exit 1
exit 0

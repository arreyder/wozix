#!/bin/sh
# KNOWN-BAD: default-/tmp scratch, no EXIT trap; failure leaks it.
set -eu
d=$(mktemp -d)
echo data > "$d/x"
[ "${A2_FIXTURE_FAIL:-0}" = 1 ] && exit 1
rm -rf "$d"

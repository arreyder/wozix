#!/bin/bash
# test-a2tnfs.sh -- deterministic host tests for tools/a2tnfs.py (A2-2068).
# Loopback UDP on 127.0.0.1 only (in-process fake tnfsd); no external network, no guest.
set -u
cd "$(dirname "$0")/.." || exit 1
export PATH="/usr/bin:/bin:$PATH"
python3 tools/test-a2tnfs.py
rc=$?
[ $rc -eq 0 ] && echo "test-a2tnfs: PASS" || echo "test-a2tnfs: FAIL"
exit $rc

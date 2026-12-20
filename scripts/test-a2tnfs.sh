#!/bin/bash
# test-a2tnfs.sh -- deterministic host tests for tools/a2tnfs.py (A2-2068).
# Loopback UDP on 127.0.0.1 only (in-process fake tnfsd); no external network, no guest.
set -u
cd "$(dirname "$0")/.." || exit 1
export PATH="/usr/bin:/bin:$PATH"
# A2-2301: run the hardened CLI/JSON/validation loopback suite plus the
# original legacy codec/client suite (both pure HOST, 127.0.0.1 only).
python3 -I -B scripts/test-a2tnfs.py
rc=$?
if [ $rc -eq 0 ]; then
    python3 -I -B tools/test-a2tnfs.py
    rc=$?
fi
[ $rc -eq 0 ] && echo "test-a2tnfs: PASS" || echo "test-a2tnfs: FAIL"
exit $rc

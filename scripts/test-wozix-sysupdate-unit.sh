#!/usr/bin/env bash
# HOST-only unit tests for tools/wozix-sysupdate.py (A2-2071): manifest
# schema, BCB integrity, boot_select matrix, Ed25519 verify. No MAME, no
# serial devices, no card writes; temp files auto-clean via TemporaryDirectory.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
python3 -m py_compile "$ROOT/tools/test-wozix-sysupdate.py"
rm -rf "$ROOT/tools/__pycache__"
python3 "$ROOT/tools/test-wozix-sysupdate.py" 2>&1 | tail -5
echo "test-wozix-sysupdate-unit: PASS"

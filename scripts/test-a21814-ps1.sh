#!/usr/bin/env bash
# A2-1814 -- run the a2e0 PS1 host checks plain and under ASan/UBSan.
# Passes --asan through; fails if either leg fails.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
python3 -I -B scripts/test-a21814-ps1.py "$@"
python3 -I -B scripts/test-a21814-ps1.py --asan "$@"

#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build/dos33cp-test
gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/dos33cp.c -o build/dos33cp-test/host
python3 -I scripts/dos33cp-host/test.py build/dos33cp-test/host

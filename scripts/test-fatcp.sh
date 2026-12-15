#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build/fatcp-test
gcc -std=c99 -Wall -Wextra -Werror -O2 -fsanitize=address,undefined \
    -fno-sanitize-recover=all apps/maux/fatcp.c -o build/fatcp-test/host
python3 -I scripts/fatcp-host/test.py build/fatcp-test/host

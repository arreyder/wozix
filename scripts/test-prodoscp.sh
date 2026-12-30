#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build/prodoscp-test
gcc -std=c99 -Wall -Wextra -Werror -O2 -fsanitize=address,undefined \
    -fno-sanitize-recover=all apps/maux/prodoscp.c -o build/prodoscp-test/host
python3 -I scripts/prodoscp-host/test.py build/prodoscp-test/host

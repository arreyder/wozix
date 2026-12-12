#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build/a2xterm-test
gcc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -o build/a2xterm-test/core apps/maux/a2xterm_core_test.c os/maux/x11/x11_proto.c
build/a2xterm-test/core

gcc -std=gnu99 -O1 -DA2XTERM_HOST -DX11_HOST -o build/a2xterm-host \
    apps/maux/a2xterm.c os/maux/x11/x11_client.c os/maux/x11/x11_proto.c
python3 -I scripts/a2xterm-host/test.py

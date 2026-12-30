#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build/net-window-tests
gcc -std=c99 -Wall -Wextra -Werror sdk/maux/common/net_window_test.c -o build/net-window-tests/net-window
gcc -std=c99 -Wall -Wextra -Werror apps/maux/xsysmon_pad_test.c -o build/net-window-tests/xsysmon-pad
build/net-window-tests/net-window
build/net-window-tests/xsysmon-pad
echo "net window and rate padding: PASS"

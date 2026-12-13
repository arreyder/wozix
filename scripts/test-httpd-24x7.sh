#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -no-pie -iquote sdk/maux/include -iquote apps/maux \
    tests/httpd/loopback.c sdk/maux/common/slab.c -o build/httpd-loopback
timeout 90 python3 -I -B tests/httpd/churn.py build/httpd-loopback

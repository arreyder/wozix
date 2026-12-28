#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -no-pie -iquote sdk/maux/include -iquote apps/maux \
    tests/httpd/core_test.c -o build/httpd-core-test
timeout 90 ./build/httpd-core-test
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -no-pie -iquote sdk/maux/include -iquote apps/maux \
    tests/httpd/loopback.c sdk/maux/common/slab.c -o build/httpd-loopback
timeout 120 python3 -I -B tests/httpd/churn.py build/httpd-loopback
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -no-pie -iquote sdk/maux/include -iquote apps/maux \
    -DHTTPD_LIMIT_TEST tests/httpd/loopback.c sdk/maux/common/slab.c -o build/httpd-limit-test
timeout 30 ./build/httpd-limit-test

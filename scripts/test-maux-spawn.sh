#!/bin/sh
# HOST launch paths, real child processes and deterministic gateway readiness.
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
for app in INETD SERVICE AWK; do
    double=
    [ "$app" != INETD ] || double=-Iapps/maux/test-double/inetd
    # shellcheck disable=SC2086
    gcc -std=c99 -O2 -Wall -Wextra -Werror $double -idirafter sdk/maux/include \
        -DTEST_"$app" scripts/spawn-host/test.c -o "$work/test"
    printf '%s: ' "$app"
    (cd "$work" && timeout 10 ./test </dev/null)
done

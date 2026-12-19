#!/bin/sh
# A2-1846: host regression for the exact-sized maux regex program
# (sdk/maux/common/regex.c).  Builds the engine plus
# sdk/maux/common/test/regex_host_test.c with plain -O2 and with
# ASan/UBSan, and requires zero failures from each.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/sdk/maux/common/regex.c
test=$root/sdk/maux/common/test/regex_host_test.c
out=${TMPDIR:-/tmp}/a21846-regex-host
mkdir -p "$out"
for variant in plain asan; do
    case $variant in
    plain) flags="-O2 -Wall" ;;
    asan)  flags="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -D_FORTIFY_SOURCE=0" ;;
    esac
    # shellcheck disable=SC2086
    cc $flags -I "$root/sdk/maux/include" -o "$out/$variant" "$test" "$src"
    ASAN_OPTIONS=detect_leaks=0 "$out/$variant" || exit 1
done

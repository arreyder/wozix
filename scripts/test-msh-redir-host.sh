#!/bin/sh
# test-msh-redir-host.sh -- A2-1160: msh child fdaction-list regression.
#
# The guest kernel resolves a FDACT_DUP's SOURCE against the PARENT's fd
# table as of spawn() time, never against a fd an earlier record in the same
# list just created (third_party/src/maux-patched/inc/sc.fdact.equ;
# PRC_FDACTIONS in src/kernel/procfile2.s). msh therefore has to translate
# `N>&M` through the parent fd M names at that point in the redirection
# walk: `CMD > FILE 2>&1` must emit DUP(target=2, source=<FILE's fd>), not
# source=1, or stderr copies the shell's own stdout and lands on the console
# (A2-1158).
#
# Compiles apps/maux/msh.c in host mode with ASan/UBSan (-Dmain=msh_main
# renames the shell's main; the test file brings the real one) and runs the
# focused record test over >, >>, dup ordering, N>&-, and a pipeline fd 1.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT="$ROOT/build/a21160"
BIN="$OUT/msh-redir-host"
mkdir -p "$OUT"
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L $SAN \
    -DMSH_HOST -DMSH_TEST_MAIN -Dmain=msh_main -I apps/maux \
    -c apps/maux/msh.c -o "$OUT/msh-redir-host-msh.o"
gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L $SAN \
    -DMSH_HOST -I apps/maux \
    -c apps/maux/msh_host_test.c -o "$OUT/msh-redir-host-test.o"
gcc $SAN "$OUT/msh-redir-host-msh.o" "$OUT/msh-redir-host-test.o" -o "$BIN"
ASAN_OPTIONS=detect_leaks=0 "$BIN"

#!/bin/sh
# A2-514: dual-toolchain maux SDK header parity gate (fast, HOST-only).
#
# Compiles ONE probe TU through BOTH SDK toolchains -- maux-cl65 (cc65) and
# mos-maux-clang (LLVM-MOS) -- so a header or macro that only works under one
# compiler (the N13 <limits.h> skew that blocked A2-490) fails here, in <5 s,
# before any MAME run. Every non-llvm header in sdk/maux/include is included
# plus the shared toolchain <fcntl.h>, with compile-time asserts that the
# SDK-owned constants (and the O_* flag values cc65 and LLVM-MOS both define)
# are identical across the two toolchains.
#
# <limits.h>: LLVM-MOS is always checked (sdk/maux/include/llvm/limits.h);
# cc65 is checked too once the N13 overlay sdk/maux/include/limits.h exists,
# so this gate passes on integ-rc8 today and automatically enforces cc65
# parity after N13 merges.
set -eu
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$REPO_ROOT"

CC65="$REPO_ROOT/sdk/maux/bin/maux-cl65"
LLVM="$REPO_ROOT/sdk/maux/bin/mos-maux-clang"
INC="$REPO_ROOT/sdk/maux/include"
[ -x "$CC65" ] || { echo "test-maux-sdk-headers: $CC65 missing" >&2; exit 1; }
[ -x "$LLVM" ] || { echo "test-maux-sdk-headers: $LLVM missing" >&2; exit 1; }
[ -d "$INC" ] || { echo "test-maux-sdk-headers: $INC missing" >&2; exit 1; }

TMP=$(mktemp -d "${TMPDIR:-/tmp}/a2-sdk-hdrs.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM

# Every non-llvm SDK header, plus the toolchain <fcntl.h> both compilers share.
HDRS=$( (cd "$INC" && find . -name '*.h' ! -path './llvm/*' | sed 's#^\./##'; echo fcntl.h) | sort -u )
N=0

{
    for h in $HDRS; do
        printf '#include <%s>\n' "$h"
        N=$((N + 1))
    done
    cat <<'C'
/* SDK-owned constants must be identical across both toolchains (ICE asserts). */
typedef char a2_assert_poll_fd0 [(MAUX_POLL_FD(0) == 1) ? 1 : -1];
typedef char a2_assert_poll_fd3 [(MAUX_POLL_FD(3) == 8) ? 1 : -1];
typedef char a2_assert_pcb_max   [(MAUX_PCB_MAX == 48) ? 1 : -1];
typedef char a2_assert_pcb_unused[(MAUX_PCB_UNUSED == 0) ? 1 : -1];
/* <fcntl.h> flag parity: cc65 and LLVM-MOS both define these values. */
typedef char a2_assert_rdonly [(O_RDONLY == 0x01) ? 1 : -1];
typedef char a2_assert_wronly [(O_WRONLY == 0x02) ? 1 : -1];
typedef char a2_assert_creat  [(O_CREAT  == 0x10) ? 1 : -1];
/* Each named shared type must exist and be usable. */
void a2_sdk_header_probe(void)
{
    int flags = O_RDONLY | O_WRONLY | O_CREAT;
    unsigned char mask = MAUX_POLL_FD(0);
    struct stat st;
    struct maux_kstat_sys ks;
    struct maux_ttygeo geo;
    st.st_size = 0;
    ks.ticks = 0;
    geo.cols = 0;
    (void)flags;
    (void)mask;
    (void)st.st_size;
    (void)ks.ticks;
    (void)geo.cols;
}
C
} >"$TMP/probe.c"

echo "== maux SDK headers under cc65 (maux-cl65) =="
"$CC65" -c -o "$TMP/cc65.o" "$TMP/probe.c" || {
    echo "test-maux-sdk-headers: cc65 header probe FAILED" >&2; exit 1; }

echo "== maux SDK headers under LLVM-MOS (mos-maux-clang) =="
"$LLVM" -c -o "$TMP/llvm.o" "$TMP/probe.c" || {
    echo "test-maux-sdk-headers: LLVM-MOS header probe FAILED" >&2; exit 1; }

cat >"$TMP/limits.c" <<'C'
#include <limits.h>
typedef char a2_path_max [(PATH_MAX == 64) ? 1 : -1];
typedef char a2_name_max [(NAME_MAX == 30) ? 1 : -1];  /* A2-1920: 30-char Minix v2 names */
typedef char a2_open_max [(OPEN_MAX == 8) ? 1 : -1];
typedef char a2_pipe_buf [(PIPE_BUF >= 1) ? 1 : -1];
C

echo "== <limits.h> POSIX limits (LLVM-MOS) =="
"$LLVM" -c -o "$TMP/limits_llvm.o" "$TMP/limits.c" || {
    echo "test-maux-sdk-headers: LLVM-MOS <limits.h> parity FAILED" >&2; exit 1; }

if [ -f "$INC/limits.h" ]; then
    echo "== <limits.h> POSIX limits (cc65 overlay) =="
    "$CC65" -c -o "$TMP/limits_cc65.o" "$TMP/limits.c" || {
        echo "test-maux-sdk-headers: cc65 <limits.h> parity FAILED" >&2; exit 1; }
    LIMITS="cc65 + llvm-mos <limits.h>"
else
    LIMITS="llvm-mos <limits.h> (cc65 overlay absent: skipped)"
fi

echo "test-maux-sdk-headers: PASS (cc65 + llvm-mos, $N headers; $LIMITS)"

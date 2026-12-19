#!/bin/sh
# A2-732: host test for the Phase 4b SDK VFS wiring (vfs_sys.c wrappers,
# fs.c chmod/rename fallback, stub_chown/stub_utime upgrades).
# HOST only: compiles the shipped SDK files with the host compiler against
# the SDK headers, mocks maux_syscall, and asserts the 0024 parameter
# blocks byte-exact. No MAME, no emulator.
#
# Usage: scripts/test-maux-vfs-sys.sh   (run from anywhere)
set -eu
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$REPO_ROOT"
OUT=$(mktemp "${TMPDIR:-/tmp}/vfs-sys-host.XXXXXX")
trap 'rm -f "$OUT"' EXIT INT TERM

# -no-pie: keeps BSS addresses in the classic low range; the shipped
# code stores only the low 16 bits of its path pointers in wire blocks,
# and the test verifies those against the actual BSS buffers it finds
# by searching [__bss_start,_end) for the length-prefixed bytes.
# -D_HAVE_size_t: the SDK's sys/types.h guards its 16-bit size_t typedef
# with that macro, which GCC 15's stddef.h no longer defines (it uses
# _SIZE_T_DEFINED); pre-defining it makes the SDK skip its typedef and
# take the host's. The -Wno pair silences 16-bit-code-on-64-bit-host
# noise in the shipped fs.c (pointer casts, sign compares).
cc -std=c99 -Wall -Wextra -Wno-pointer-to-int-cast -Wno-sign-compare -O0 -no-pie \
    -D_HAVE_size_t=1 \
    -I sdk/maux/include -I sdk/maux/common \
    -o "$OUT" sdk/maux/common/vfs_sys_host_test.c \
    sdk/maux/common/vfs_sys.c sdk/maux/common/fs.c \
    sdk/maux/common/stub_chown.c sdk/maux/common/stub_utime.c \
    sdk/maux/common/stub_link.c sdk/maux/common/stub_sync.c \
    sdk/maux/common/osmaperrno.c
"$OUT"

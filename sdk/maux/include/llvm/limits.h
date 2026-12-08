/* maux SDK, LLVM-MOS only: compiler limits.h plus POSIX path/io limits. */
#include_next <limits.h>
#ifndef _MAUX_LLVM_LIMITS_H
#define _MAUX_LLVM_LIMITS_H
#ifndef PATH_MAX
#define PATH_MAX 64
#endif
#ifndef NAME_MAX
#define NAME_MAX 15
#endif
#ifndef LINE_MAX
#define LINE_MAX 256
#endif
/* maux pipe rings hold at most 255 bytes and PRC_WRITE writes min(req, room)
 * whenever room > 0 rather than blocking until room >= req; concurrent writers
 * with len > 1 can interleave, so only 1-byte writes are strictly atomic. */
#ifndef PIPE_BUF
#define PIPE_BUF 1
#endif
/* No vectored-I/O syscalls exist (no readv/writev); 16 is the POSIX minimum
 * callers may assume when sizing iovec loops. ProDOS has no symlinks, so no
 * loop can form; 8 is the POSIX minimum for portable symlink-depth code. */
#ifndef IOV_MAX
#define IOV_MAX 16
#endif
#ifndef SYMLOOP_MAX
#define SYMLOOP_MAX 8
#endif
#ifndef OPEN_MAX
#define OPEN_MAX 8
#endif
#ifndef ARG_MAX
#define ARG_MAX 1024
#endif
#ifndef SSIZE_MAX
#define SSIZE_MAX 32767
#endif
#endif

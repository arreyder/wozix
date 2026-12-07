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
/* N19 (third_party/patches/maux/0015-kernel-pipe-atomic-128.patch): the
 * patched kernel makes any write of 1..PIPE_BUF bytes atomic -- it blocks
 * until room >= req (or returns ERR_PIPE if the last reader closes) and then
 * writes all req bytes contiguously in one masked kernel body. Requests
 * larger than PIPE_BUF keep the streaming min(req, room) behavior. Pending
 * MAME 0.285 qualification of the 0015 kernel patch. */
#ifndef PIPE_BUF
#define PIPE_BUF 128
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

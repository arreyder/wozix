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
#ifndef PIPE_BUF
#define PIPE_BUF 256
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

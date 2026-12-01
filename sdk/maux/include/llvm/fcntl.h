/* maux SDK, LLVM-MOS only: fcntl.h plus POSIX fcntl() constants/prototype. */
#include_next <fcntl.h>
#ifndef _MAUX_LLVM_FCNTL_H
#define _MAUX_LLVM_FCNTL_H
#ifndef F_DUPFD
#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#endif
#ifndef FD_CLOEXEC
#define FD_CLOEXEC 1
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x0400
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC  0x0800
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0x1000
#endif
int fcntl(int fd, int cmd, ...);
#endif

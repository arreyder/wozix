/* maux SDK: <utime.h> for cc65 and LLVM-MOS (A2-701).
 * POSIX prototypes; the implementations are ENOSYS stubs
 * (sdk/maux/common/stub_utime.c) until the VFS grows a set-times path,
 * so callers must handle ENOSYS (touch(1) does: create-only).
 * cc65 ships no <sys/time.h>, so struct timeval is defined here when
 * the toolchain header has not already defined it (LLVM-MOS). */
#ifndef _MAUX_UTIME_H
#define _MAUX_UTIME_H
#ifndef _UTIME_H
#define _UTIME_H
#endif
#include <sys/types.h>
#include <time.h>

#ifndef _SYS_TIME_H
struct timeval {
    time_t tv_sec;
    long tv_usec;
};
#endif

struct utimbuf {
    time_t actime;                        /* access time */
    time_t modtime;                       /* modification time */
};

int utime(const char *path, const struct utimbuf *times);
int utimes(const char *path, const struct timeval times[2]);

#endif /* MAUX_UTIME_H */

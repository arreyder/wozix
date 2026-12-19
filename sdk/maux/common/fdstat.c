/* SYS_FDSTAT wrapper kept in its own translation unit so fileio.o
 * (lseek/fsync) does not pull fs.o -> stat.o/ptime.o/proc.o/malloc.o. */
#include <errno.h>
#include "internal.h"

int maux_fdstat(int fd)
{
    unsigned char p;
    unsigned r;
    if ((unsigned)fd >= 8u) {
        errno = EBADF;
        return -1;
    }
    p = (unsigned char)fd;
    r = maux_syscall_a(SYS_FDSTAT, &p);
    if (r & 0x100) {
        maux_fail((unsigned char)r);
        errno = EBADF;
        return -1;
    }
    return r & 0xFF;
}

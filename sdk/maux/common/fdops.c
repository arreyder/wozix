/* POSIX fd operations (isatty, dup, dup2, pipe) separated from fs.c so
 * path/directory calls do not pull proc.o (maux_spawn -> malloc/free) and
 * fd calls do not pull fs.o (access -> stat.o -> ptime.o). */
#include <errno.h>
#include <unistd.h>
#include "internal.h"

int isatty(int fd)
{
    int t = maux_fdstat(fd);
    if (t >= FD_DEV_BASE)
        return 1;
    if (t >= 0)
        errno = ENOTTY;
    return 0;
}

int dup(int fd)
{
    int n;
    if (maux_fdstat(fd) < 0)
        return -1;
    for (n = 0; n < 8; ++n)
        if (maux_fdstat(n) < 0)
            return maux_dup2(fd, n);
    errno = EMFILE;
    return -1;
}

int dup2(int oldfd, int newfd)
{
    return maux_dup2(oldfd, newfd);
}

int pipe(int fds[2])
{
    return maux_pipe(fds);
}

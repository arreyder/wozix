/* fcntl() in its own archive object (A2-3525) so callers of fcntl()/O_NONBLOCK
 * do not pull posixextra.o -> stdio-full -> malloc/free into an inetd image.
 * Semantics unchanged from posixextra.c: F_SETFL O_NONBLOCK needs the direct
 * kernel (patch 0013), sockets use maux_sock_nonblock, files maux_nb_set. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <unistd.h>
#include <net.h>
#include "internal.h"

#ifndef F_DUPFD
#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#endif

/* O_NONBLOCK needs the direct-boot kernel (patch 0013). SYS_CRED tells that kernel from
 * the others; one built before 0013 would take the flag and still wait. */
static int can_not_wait(void)
{
    unsigned char parm[3];
    parm[0] = parm[1] = parm[2] = 0;
    return !(maux_syscall_a(SYS_CRED, parm) & 0x100);
}

#ifndef __CC65__
extern int maux_sock_nonblock(unsigned char id, int set) MAUX_WEAK;
#endif

/* F_GETFL / F_SETFL of NET_FD(id); -1 = no connections in this program */
static int sock_flags(int fd, int set)
{
#ifndef __CC65__
    if (maux_sock_nonblock)
        return maux_sock_nonblock((unsigned char)fd, set);
#endif
    (void)fd;
    (void)set;
    return -1;
}

int fcntl(int fd, int cmd, ...)
{
    va_list ap;
    int arg, n;
    if (cmd == F_SETFL || cmd == F_GETFL) {
        unsigned char sock = fd >= NET_FD_BASE;
        va_start(ap, cmd);
        arg = cmd == F_SETFL ? va_arg(ap, int) : 0;
        va_end(ap);
        n = (arg & O_NONBLOCK) != 0;
        if (sock) {
            n = sock_flags(fd, cmd == F_GETFL ? -1 : n);
            if (n < 0) {
                errno = EBADF;
                return -1;
            }
            return cmd == F_GETFL && n ? O_RDWR | O_NONBLOCK : cmd == F_GETFL ? O_RDWR : 0;
        }
        if (maux_fdstat(fd) < 0) {
            errno = EBADF;
            return -1;
        }
        if (cmd == F_GETFL)
            return maux_nb_get(fd) ? O_RDWR | O_NONBLOCK : O_RDWR;
        if (n && !can_not_wait()) {
            errno = ENOSYS;
            return -1;
        } else
            maux_nb_set(fd, n);
        return 0;
    }
    if (maux_fdstat(fd) < 0)
        return -1;
    switch (cmd) {
    case F_DUPFD:
        va_start(ap, cmd);
        arg = va_arg(ap, int);
        va_end(ap);
        if (arg < 0 || arg >= 8) {
            errno = EINVAL;
            return -1;
        }
        for (n = arg; n < 8; ++n)
            if (maux_fdstat(n) < 0)
                return dup2(fd, n);
        errno = EMFILE;
        return -1;
    case F_GETFD:
    case F_SETFD:
        return 0;
    default:
        errno = EINVAL;
        return -1;
    }
}


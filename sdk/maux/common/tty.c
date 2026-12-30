/* termios over maux's SYS_TTYMODE (ICANON, ECHO, OPOST). The kernel call
 * sets the flags and returns the old ones, so tcgetattr sets and restores,
 * as maux's own stty does. */
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <kstat.h>
#include "internal.h"

#define TMD_ICANON 1
#define TMD_ECHO   2
#define TMD_OPOST  4

static int ttymode(int fd, unsigned char flags)
{
    unsigned char p[2];
    unsigned r;
    if (fd < 0 || fd > 7) {
        errno = EBADF;
        return -1;
    }
    p[0] = (unsigned char)fd;
    p[1] = flags;
    r = maux_syscall_a(SYS_TTYMODE, p);
    if (r & 0x100) {
        maux_fail((unsigned char)r);
        errno = ENOTTY;
        return -1;
    }
    return r & 0xFF;
}

int tcgetattr(int fd, struct termios *t)
{
    int m = ttymode(fd, TMD_ICANON | TMD_ECHO | TMD_OPOST);
    if (m < 0)
        return -1;
    ttymode(fd, (unsigned char)m);
    memset(t, 0, sizeof *t);
    t->c_lflag = ISIG | (m & TMD_ICANON ? ICANON : 0) | (m & TMD_ECHO ? ECHO : 0);
    t->c_oflag = m & TMD_OPOST ? OPOST : 0;
    t->c_cc[0] = 3;                 /* ^C, always a signal on maux */
    return 0;
}

int tcsetattr(int fd, int when, const struct termios *t)
{
    (void)when;
    return ttymode(fd, (t->c_lflag & ICANON ? TMD_ICANON : 0) | (t->c_lflag & ECHO ? TMD_ECHO : 0)
                           | (t->c_oflag & OPOST ? TMD_OPOST : 0)) < 0 ? -1 : 0;
}

int ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    struct winsize *ws;
    struct maux_ttygeo g;
    if (req == TIOCGWINSZ) {
        va_start(ap, req);
        ws = va_arg(ap, struct winsize *);
        va_end(ap);
        if (!ws) {
            errno = EINVAL;
            return -1;
        }
        if (maux_ttygeo(fd, &g) < 0) {
            if (errno != EBADF)
                errno = ENOTTY;
            return -1;
        }
        ws->ws_col = g.cols;
        ws->ws_row = g.rows;
        ws->ws_xpixel = 0;
        ws->ws_ypixel = 0;
        return 0;
    }
    errno = ENOTTY;
    return -1;
}

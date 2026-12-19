/* read/write/_Exit for LLVM-MOS programs on maux. The common libc's stdio
 * (printf, fgets, fopen, ...) sits on these. fds 0-2 default to maux text
 * ('\n' <-> $8D, bit 7 set/cleared); maux_set_binary(fd, 1) switches any of
 * fds 0-2 to raw pass-through for binary filters (tar, hexdump, sha256sum).
 * Other fds (3+) always pass bytes verbatim. */
#include <errno.h>
#include <unistd.h>
#include "../common/internal.h"   /* maux_nbmask (A2-961) */

#define SYS_EXIT  2
#define SYS_READ  0xCA
#define SYS_WRITE 0xCB
#define MLI_EOF   0x4C

static struct {
    unsigned char count, ref;
    void *buf;
    unsigned req, trans;
} rw;

static unsigned char tbuf[256];   /* one maux WRITE per 255 bytes of tty text */
static unsigned char line[256];
static unsigned llen, lpos;
static unsigned char binmask;     /* bit 0..2: raw binary mode for fd 0..2 */
static const unsigned char fdbit[3] = { 1, 2, 4 };

#define fail maux_fail

void maux_rw_reset(int fd)
{
    if (fd == 0)
        llen = lpos = 0;
}

int maux_set_binary(int fd, int on)
{
    int prev;
    if ((unsigned)fd >= 8u) {
        errno = EBADF;
        return -1;
    }
    if (fd >= 3)
        return 1;
    prev = (binmask & fdbit[fd]) ? 1 : 0;
    if (on)
        binmask |= fdbit[fd];
    else
        binmask &= (unsigned char)~fdbit[fd];
    if (fd == 0)
        llen = lpos = 0;
    return prev;
}

int maux_get_binary(int fd)
{
    if ((unsigned)fd >= 8u) {
        errno = EBADF;
        return -1;
    }
    if (fd >= 3)
        return 1;
    return (binmask & fdbit[fd]) ? 1 : 0;
}

static unsigned char call(unsigned char c, int fd, void *buf, unsigned n)
{
    if ((unsigned)fd >= 8u)
        return 0x43;
    rw.count = 4;
    rw.ref = (unsigned char)fd;
    rw.buf = buf;
    /* A2-961: bit 15 of the count asks the kernel not to wait (O_NONBLOCK) */
    if (n > 0x7FFF)
        n = 0x7FFF;
    if (maux_nbmask && maux_nb_get(fd))
        n |= 0x8000;
    rw.req = n;
    rw.trans = 0;
    return maux_syscall(c, &rw);
}

int write(int fd, const void *buf, unsigned count)
{
    const unsigned char *p = buf;
    unsigned left = count, done = 0;
    unsigned char e, raw;
    if ((unsigned)fd >= 8u)
        return fail(0x43);
    raw = (fd >= 3 || (binmask & fdbit[fd]));
    while (left) {
        const unsigned char *src;
        unsigned n;
        if (raw) {
            src = p;
            n = left;
        } else {
            unsigned char k = left > 255 ? 255 : (unsigned char)left, i;
            for (i = 0; i != k; ++i) {
                unsigned char c = p[i];
                tbuf[i] = (c == '\n' ? 0x0D : c) | 0x80;
            }
            src = tbuf;
            n = k;
        }
        while (n) {
            if ((e = call(SYS_WRITE, fd, (void *)src, n)) != 0)
                return done ? (int)done : fail(e);
            if (!rw.trans)
                return (int)done;
            done += rw.trans;
            src += rw.trans;
            n -= rw.trans;
            p += rw.trans;
            left -= rw.trans;
        }
    }
    return (int)done;
}

int read(int fd, void *buf, unsigned count)
{
    unsigned char *p = buf;
    unsigned done = 0;
    unsigned char e;
    if ((unsigned)fd >= 8u)
        return fail(0x43);
    if (!count)
        return 0;
    if (fd >= 3 || (binmask & fdbit[fd])) {
        e = call(SYS_READ, fd, buf, count);
        if (e == MLI_EOF)
            return 0;
        if (e)
            return fail(e);
        return rw.trans;
    }
    if (fd != 0) {
        /* Unbuffered text read on non-stdin fd (1/2) */
        unsigned k = count > sizeof tbuf ? sizeof tbuf : count;
        unsigned i;
        e = call(SYS_READ, fd, tbuf, k);
        if (e == MLI_EOF)
            return 0;
        if (e)
            return fail(e);
        for (i = 0; i < rw.trans; ++i) {
            unsigned char c = tbuf[i] & 0x7F;
            p[i] = c == 0x0D ? '\n' : c;
        }
        return rw.trans;
    }
    if (lpos >= llen) {
        e = call(SYS_READ, fd, line, sizeof line);
        if (e == MLI_EOF)
            rw.trans = 0;
        else if (e)
            return fail(e);
        llen = rw.trans;
        lpos = 0;
        if (!llen)
            return 0;                   /* ^D or EOF */
    }
    while (done < count && lpos < llen) {
        unsigned char c = line[lpos++] & 0x7F;
        *p++ = c == 0x0D ? '\n' : c;
        ++done;
    }
    return done;
}

void _Exit(int status)
{
    static unsigned char st;
    st = (unsigned char)status;
    maux_syscall(SYS_EXIT, &st);
    for (;;)
        ;
}

/* The common libc's putchar/puts end here. */
void __putchar(char c)
{
    write(1, &c, 1);
}

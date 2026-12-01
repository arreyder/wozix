/* read/write/_Exit for LLVM-MOS programs on maux. The common libc's stdio
 * (printf, fgets, fopen, ...) sits on these. fds 0-2 default to maux text
 * ('\n' <-> $8D, bit 7 set/cleared); maux_set_binary(fd, 1) switches any of
 * fds 0-2 to raw pass-through for binary filters (tar, hexdump, sha256sum).
 * Other fds (3+) always pass bytes verbatim. */
#include <errno.h>
#include <unistd.h>

unsigned char maux_syscall(unsigned char call, void *parm);
extern unsigned char __oserror;
int __osmaperrno(unsigned char oserror);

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

int maux_fail(unsigned char code);
#define fail maux_fail

void maux_rw_reset(int fd)
{
    if (fd == 0)
        llen = lpos = 0;
}

int maux_set_binary(int fd, int on)
{
    int prev;
    if (fd < 0 || fd > 7) {
        errno = EBADF;
        return -1;
    }
    if (fd >= 3)
        return 1;
    prev = (binmask & (1u << fd)) ? 1 : 0;
    if (on)
        binmask |= (unsigned char)(1u << fd);
    else
        binmask &= (unsigned char)~(1u << fd);
    if (fd == 0)
        llen = lpos = 0;
    return prev;
}

int maux_get_binary(int fd)
{
    if (fd < 0 || fd > 7) {
        errno = EBADF;
        return -1;
    }
    if (fd >= 3)
        return 1;
    return (binmask & (1u << fd)) ? 1 : 0;
}

static unsigned char call(unsigned char c, int fd, void *buf, unsigned n)
{
    rw.count = 4;
    rw.ref = (unsigned char)fd;
    rw.buf = buf;
    rw.req = n;
    rw.trans = 0;
    return maux_syscall(c, &rw);
}

int write(int fd, const void *buf, unsigned count)
{
    const unsigned char *p = buf;
    unsigned left = count, done = 0;
    unsigned char e, k, i, c;
    if (!count)
        return 0;
    if (fd >= 3 || (fd >= 0 && (binmask & (1u << fd)))) {
        if ((e = call(SYS_WRITE, fd, (void *)buf, count)) != 0)
            return fail(e);
        return rw.trans;
    }
    while (left) {              /* 255-byte chunks: an 8-bit loop index */
        k = left > 255 ? 255 : (unsigned char)left;
        for (i = 0; i != k; ++i) {
            c = p[i];
            tbuf[i] = (c == '\n' ? 0x0D : c) | 0x80;
        }
        if ((e = call(SYS_WRITE, fd, tbuf, k)) != 0)
            return done ? (int)done : fail(e);
        done += rw.trans;
        if (rw.trans < k)
            break;
        p += k;
        left -= k;
    }
    return (int)done;
}

int read(int fd, void *buf, unsigned count)
{
    unsigned char *p = buf;
    unsigned done = 0;
    unsigned char e;
    if (!count)
        return 0;
    if (fd >= 3 || (fd >= 0 && (binmask & (1u << fd)))) {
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

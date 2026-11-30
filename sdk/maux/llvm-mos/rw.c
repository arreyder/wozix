/* read/write/_Exit for LLVM-MOS programs on maux. The common libc's stdio
 * (printf, fgets, fopen, ...) sits on these. fds 0-2 are the tty: '\n' is
 * maux's $8D and text is high-bit; other fds pass bytes verbatim.
 * tty reads go through a 256-byte line buffer: one maux READ per committed
 * line instead of one per byte. (maux honours request_count -- re-tested
 * 2026-11-30, docs/upstream/E13-*; an earlier note said otherwise.) */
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

static unsigned char tbuf[256];   /* one maux WRITE per 256 bytes of tty text */
static unsigned char line[256];
static unsigned char llen, lpos;

int maux_fail(unsigned char code);
#define fail maux_fail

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
    unsigned left = count;
    unsigned char e, k, i, c;
    if (fd >= 3) {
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
            return fail(e);
        p += k;
        left -= k;
    }
    return count;
}

int read(int fd, void *buf, unsigned count)
{
    unsigned char *p = buf;
    unsigned done = 0;
    unsigned char e;
    if (fd >= 3) {
        e = call(SYS_READ, fd, buf, count);
        if (e == MLI_EOF)
            return 0;
        if (e)
            return fail(e);
        return rw.trans;
    }
    if (!count)
        return 0;
    if (lpos >= llen) {
        e = call(SYS_READ, fd, line, sizeof line);
        if (e == MLI_EOF)
            rw.trans = 0;
        else if (e)
            return fail(e);
        llen = (unsigned char)rw.trans;
        lpos = 0;
        if (!llen)
            return 0;                   /* ^D on an empty line */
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

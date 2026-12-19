/* tinyfmt.h -- unbuffered small-buffer output for maux tools (A2-672).
 *
 * A tool that only prints numbers and short strings does not need <stdio.h>:
 * pulling in printf/mini-stdio costs several KiB. These helpers write straight
 * through the SDK's write(2) and pull in nothing else, so a tool that uses them
 * instead of printf shrinks. Header-only and static inline: a non-caller pays
 * 0 B, and both toolchains (cc65 and llvm-mos) compile it unchanged.
 *
 * Every helper returns 0 on success and -1 when the write fails (a short write
 * is a failure here: these are single-digit or whole-string writes). The caller
 * owns the descriptor; nothing is buffered by default, which is what makes them
 * safe to use before the console or a pipe is ready.  TF_BUFFERED opts into
 * the fd-1 buffer described at tf_putc below (A2-1921).
 */
#ifndef MAUX_TINYFMT_H
#define MAUX_TINYFMT_H

#include <unistd.h>             /* write(2): the SDK's on the target */

/* A2-1921: opt-in buffered stdout.  A tool that renders many small pieces
 * (lsslot) defines TF_BUFFERED before including this header: fd 1 stages in
 * tf_buf and is flushed when the buffer fills or a '\n' arrives (one write
 * per line), and tf_flush() drains the tail before exit.  fd 2 and every
 * other descriptor stay unbuffered, and a tool that does not opt in gets
 * the write-through helpers below unchanged, so it pays nothing. */
#ifdef TF_BUFFERED
#ifndef TF_BUF_SIZE
#define TF_BUF_SIZE 128
#endif
static char tf_buf[TF_BUF_SIZE];
static unsigned tf_bn;

/* noinline: a call site stays a call; inlined at lsslot's ~200 print sites
 * the staging branches cost ~10 KiB of LTO code (measured A2-1921). */
static __attribute__((noinline, unused)) int tf_flush(void)
{
    unsigned n = tf_bn;

    tf_bn = 0;
    return n == 0 ? 0 : (write(1, tf_buf, n) == (int)n ? 0 : -1);
}

static __attribute__((noinline, unused)) int tf_putc(int fd, char c)
{
    if (fd == 1) {
        tf_buf[tf_bn++] = c;
        if (c == '\n' || tf_bn == sizeof tf_buf)
            return tf_flush();
        return 0;
    }
    return write(fd, &c, 1) == 1 ? 0 : -1;
}

static __attribute__((noinline, unused)) int tf_write(int fd, const char *s, unsigned n)
{
    unsigned i;

    if (fd != 1)
        return n == 0 ? 0 : (write(fd, s, n) == (int)n ? 0 : -1);
    for (i = 0; i < n; i++)
        if (tf_putc(1, s[i]) != 0)
            return -1;
    return 0;
}
#else
static inline int tf_putc(int fd, char c)
{
    return write(fd, &c, 1) == 1 ? 0 : -1;
}

static inline int tf_write(int fd, const char *s, unsigned n)
{
    return n == 0 ? 0 : (write(fd, s, n) == (int)n ? 0 : -1);
}
#endif

static inline int tf_puts(int fd, const char *s)
{
    unsigned n = 0;

    if (!s)
        return -1;
    while (s[n])
        n++;
    return tf_write(fd, s, n);
}

static inline int tf_nl(int fd)
{
    return tf_putc(fd, '\n');
}

/* Decimal, unsigned. 0 prints as "0". */
static inline int tf_u32(int fd, unsigned long v)
{
    char b[12];
    int i = 0;

    if (v == 0)
        return tf_putc(fd, '0');
    while (v > 0 && i < (int)sizeof b) {
        b[i++] = (char)('0' + (int)(v % 10UL));
        v /= 10UL;
    }
    while (i > 0)
        if (tf_putc(fd, b[--i]) != 0)
            return -1;
    return 0;
}

/* Decimal, signed. */
static inline int tf_i32(int fd, long v)
{
    if (v < 0) {
        if (tf_putc(fd, '-') != 0)
            return -1;
        return tf_u32(fd, (unsigned long)(-(v + 1)) + 1UL);   /* avoids LONG_MIN overflow */
    }
    return tf_u32(fd, (unsigned long)v);
}

/* Two lowercase hex digits. */
static inline int tf_hex8(int fd, unsigned v)
{
    static const char h[] = "0123456789abcdef";

    if (tf_putc(fd, h[(v >> 4) & 0x0F]) != 0)
        return -1;
    return tf_putc(fd, h[v & 0x0F]);
}

/* Four lowercase hex digits. */
static inline int tf_hex16(int fd, unsigned v)
{
    if (tf_hex8(fd, (v >> 8) & 0xFF) != 0)
        return -1;
    return tf_hex8(fd, v & 0xFF);
}

/* Two uppercase hex digits (the printf("%02X") form). */
static inline int tf_hex8u(int fd, unsigned v)
{
    static const char h[] = "0123456789ABCDEF";

    if (tf_putc(fd, h[(v >> 4) & 0x0F]) != 0)
        return -1;
    return tf_putc(fd, h[v & 0x0F]);
}

/* Left-justified field: writes s, then pads with spaces to width (never
 * truncates). This replaces printf("%-Ns", ...) without pulling in printf. */
static inline int tf_pad(int fd, const char *s, unsigned width)
{
    unsigned n = 0;

    if (!s)
        return -1;
    while (s[n])
        n++;
    if (tf_write(fd, s, n) != 0)
        return -1;
    while (n < width) {
        if (tf_putc(fd, ' ') != 0)
            return -1;
        n++;
    }
    return 0;
}

/* Dotted-quad IPv4, e.g. 198.51.100.2. */
static inline int tf_ip4(int fd, unsigned a, unsigned b, unsigned c, unsigned d)
{
    if (tf_u32(fd, a) != 0 || tf_putc(fd, '.') != 0 ||
        tf_u32(fd, b) != 0 || tf_putc(fd, '.') != 0 ||
        tf_u32(fd, c) != 0 || tf_putc(fd, '.') != 0)
        return -1;
    return tf_u32(fd, d);
}

#endif /* MAUX_TINYFMT_H */

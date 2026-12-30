/* Lightweight weak stdin/stdout/stderr for LLVM-MOS maux programs that do not
 * call fopen()/fclose()/fseek()/setvbuf().
 *
 * Every public symbol here is WEAK so any program referencing fopen, freopen,
 * fdopen, fmemopen, popen, fclose, fseek, ftell, setvbuf, or tmpfile cleanly
 * extracts STRONG libc.a(stdio-full.c.obj) instead.
 *
 * Programs that only use printf/fprintf/puts/putchar/fputs/fputc/fwrite/fread/
 * fgets/fgetc/getchar/ungetc/fflush/feof/ferror/clearerr/fileno on stdin,
 * stdout, and stderr avoid ~6-8 KiB of dead stdio-full + malloc + free +
 * fopen + open + maux_mkpath + remove code while preserving real stderr -> fd 2
 * and line-buffered stdout.
 *
 * struct _FILE's first byte MUST stay `signed char fd` to match fileno(). */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define F_EOF   1u
#define F_ERR   2u
#define F_UNGET 4u

struct _FILE {
    signed char fd;
    unsigned char flags;
    unsigned char unget;
};

static struct _FILE m_in  = { 0, 0, 0 };
static struct _FILE m_out = { 1, 0, 0 };
static struct _FILE m_err = { 2, 0, 0 };

/* A2-1930: 255 B (was 64) so an 80-col line -- and mshwrap's PTY relay of
 * it -- is one write(1) instead of two. 255 keeps out_len 8-bit (no code
 * growth). Tools with no soft-stack room for +191 B (check-tool-stack) link
 * the 64 B build instead: MAUX_STDIO_BUF=64 in mos-maux-clang selects
 * ministdio64.o, compiled from this file with -DOUT_BUF_SIZE=64u. */
#ifndef OUT_BUF_SIZE
#define OUT_BUF_SIZE 255u
#endif
static unsigned char out_buf[OUT_BUF_SIZE];
static unsigned char out_len;

__attribute__((weak)) FILE *stdin  = &m_in;
__attribute__((weak)) FILE *stdout = &m_out;
__attribute__((weak)) FILE *stderr = &m_err;

static int flush_stdout(void)
{
    unsigned char n = out_len;
    if (!n)
        return 0;
    out_len = 0;
    if (write(1, out_buf, n) != (int)n) {
        m_out.flags |= F_ERR;
        return EOF;
    }
    return 0;
}

__attribute__((destructor))
static void ministdio_fini(void)
{
    if (out_len)
        (void)flush_stdout();
}

__attribute__((weak)) int fflush(FILE *f)
{
    if (!f || f->fd == 1)
        return flush_stdout();
    return 0;
}

__attribute__((weak)) int fputc(int c, FILE *f)
{
    unsigned char ch = (unsigned char)c;
    if (!f)
        return EOF;
    if (f->fd == 1) {
        out_buf[out_len++] = ch;
        if (ch == '\n' || out_len == OUT_BUF_SIZE)
            if (flush_stdout() == EOF)
                return EOF;
        return ch;
    }
    if (write(f->fd, &ch, 1) != 1) {
        f->flags |= F_ERR;
        return EOF;
    }
    return ch;
}

__attribute__((weak)) int putchar(int c)
{
    return fputc(c, stdout);
}

__attribute__((weak)) int putc(int c, FILE *f)
{
    return fputc(c, f);
}

__attribute__((weak)) size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *f)
{
    size_t total;
    int r;
    if (!f || !size || !nmemb)
        return 0;
    total = size * nmemb;
    if (f->fd == 1 && out_len)
        if (flush_stdout() == EOF)
            return 0;
    r = write(f->fd, ptr, (unsigned)total);
    if (r < 0) {
        f->flags |= F_ERR;
        return 0;
    }
    return (size_t)r / size;
}

__attribute__((weak)) int fputs(const char *s, FILE *f)
{
    size_t len = strlen(s);
    if (!len)
        return 0;
    return fwrite(s, 1, len, f) == len ? 0 : EOF;
}

__attribute__((weak)) int puts(const char *s)
{
    if (fputs(s, stdout) == EOF)
        return EOF;
    return fputc('\n', stdout) == EOF ? EOF : 0;
}

__attribute__((weak)) int fgetc(FILE *f)
{
    unsigned char ch;
    int r;
    if (!f)
        return EOF;
    if (f->flags & F_UNGET) {
        f->flags &= (unsigned char)~F_UNGET;
        return f->unget;
    }
    r = read(f->fd, &ch, 1);
    if (r == 1)
        return ch;
    if (r == 0)
        f->flags |= F_EOF;
    else
        f->flags |= F_ERR;
    return EOF;
}

__attribute__((weak)) int getchar(void)
{
    return fgetc(stdin);
}

/* getc must be DEFINED here, not left to fall through to libc.a. libmaux.a's
 * getdelim/getline call getc; with no definition in this archive the linker
 * extracts libc.a(getc), which reaches for libc's own FILE machinery instead
 * of this file's fgetc/ferror above. Keep it weak like every other symbol
 * here so a program-provided stdio still overrides it. */
__attribute__((weak)) int getc(FILE *f)
{
    return fgetc(f);
}

__attribute__((weak)) int ungetc(int c, FILE *f)
{
    if (!f || c == EOF)
        return EOF;
    f->unget = (unsigned char)c;
    f->flags = (unsigned char)((f->flags | F_UNGET) & ~F_EOF);
    return (unsigned char)c;
}

__attribute__((weak)) char *fgets(char *s, int n, FILE *f)
{
    char *p = s;
    int c;
    if (!f || n <= 0)
        return 0;
    while (n > 1) {
        c = fgetc(f);
        if (c == EOF)
            break;
        *p++ = (char)c;
        --n;
        if (c == '\n')
            break;
    }
    if (p == s)
        return 0;
    *p = 0;
    return s;
}

__attribute__((weak)) size_t fread(void *ptr, size_t size, size_t nmemb, FILE *f)
{
    unsigned char *dst = (unsigned char *)ptr;
    size_t total, got = 0;
    if (!f || !size || !nmemb)
        return 0;
    total = size * nmemb;
    if ((f->flags & F_UNGET) && got < total) {
        f->flags &= (unsigned char)~F_UNGET;
        dst[got++] = f->unget;
    }
    while (got < total) {
        int r = read(f->fd, dst + got, (unsigned)(total - got));
        if (r > 0) {
            got += (size_t)r;
        } else {
            if (r == 0)
                f->flags |= F_EOF;
            else
                f->flags |= F_ERR;
            break;
        }
    }
    return got / size;
}

__attribute__((weak)) int feof(FILE *f)
{
    return f && (f->flags & F_EOF) ? 1 : 0;
}

__attribute__((weak)) int ferror(FILE *f)
{
    return f && (f->flags & F_ERR) ? 1 : 0;
}

__attribute__((weak)) void clearerr(FILE *f)
{
    if (f)
        f->flags &= (unsigned char)~(F_EOF | F_ERR);
}

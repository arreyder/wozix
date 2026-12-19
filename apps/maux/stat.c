/* stat -- display file and ProDOS metadata
 *   stat [-c FORMAT] file...
 * Format specifiers:
 *   %n  file name
 *   %s  size in bytes
 *   %b  blocks allocated (512-byte ProDOS blocks)
 *   %F  file type description
 *   %a  access permissions in octal
 *   %u  uid (0 on maux)
 *   %g  gid (0 on maux)
 *   %f  raw mode in hex
 */

#include "cli_help.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *type_name(mode_t m)
{
    if (S_ISDIR(m)) return "directory";
    if (S_ISCHR(m)) return "character special file";
    if (S_ISFIFO(m)) return "fifo";
    return "regular file";
}

/* A2-1775: buffered formatting, one write() per file.  print_fmt /
 * print_default previously issued a putchar/fputs/printf per field
 * (ministdio re-parse per number); the whole record now renders into
 * a static buffer with pair-table digits and leaves in one write(). */
static const char st_dec2[201] =
    "00010203040506070809"
    "10111213141516171819"
    "20212223242526272829"
    "30313233343536373839"
    "40414243444546474849"
    "50515253545556575859"
    "60616263646566676869"
    "70717273747576777879"
    "80818283848586878889"
    "90919293949596979899";
static char st_buf[512];
static unsigned st_len;

static void st_flush(void);

static void st_ch(char c)
{
    if (st_len == sizeof st_buf)
        st_flush();
    st_buf[st_len++] = c;
}

static void st_str(const char *s)
{
    while (*s)
        st_ch(*s++);
}

static void st_u(unsigned long v)
{
    char d[20];
    int nd = 0;
    if (v == 0) {
        d[nd++] = '0';
    } else if (v <= 65535UL) {
        /* A2-1842: 16-bit fast path -- unsigned division is __udivhi3,
         * the 32-bit loop pays __udivsi3 per two digits. */
        unsigned w = (unsigned)v;
        while (w >= 100u) {
            unsigned q = w / 100u;
            unsigned r = w - q * 100u;
            d[nd++] = st_dec2[r * 2 + 1];
            d[nd++] = st_dec2[r * 2];
            w = q;
        }
        if (w >= 10u) {
            d[nd++] = st_dec2[w * 2 + 1];
            d[nd++] = st_dec2[w * 2];
        } else {
            d[nd++] = (char)('0' + (int)w);
        }
    } else if (v <= 6553599UL) {
        /* A2-1842: one long division by 10,000, then two pair lookups.
         * The plain loop paid __udivsi3 per two digits; this pays one for
         * the whole number plus 16-bit arithmetic. */
        unsigned long q = v / 10000UL;
        unsigned r = (unsigned)(v - q * 10000UL);
        unsigned r1 = r / 100u;
        unsigned r2 = r - r1 * 100u;
        unsigned w = (unsigned)q;
        /* digits are stored little-endian and reversed on output: the 4
         * low digits of r come first, then the quotient's digits. */
        d[nd++] = st_dec2[r2 * 2 + 1];
        d[nd++] = st_dec2[r2 * 2];
        d[nd++] = st_dec2[r1 * 2 + 1];
        d[nd++] = st_dec2[r1 * 2];
        while (w >= 100u) {
            unsigned qq = w / 100u;
            unsigned rr = w - qq * 100u;
            d[nd++] = st_dec2[rr * 2 + 1];
            d[nd++] = st_dec2[rr * 2];
            w = qq;
        }
        if (w >= 10u) {
            d[nd++] = st_dec2[w * 2 + 1];
            d[nd++] = st_dec2[w * 2];
        } else if (w != 0) {
            d[nd++] = (char)('0' + (int)w);
        }
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v - q * 100UL);
            d[nd++] = st_dec2[r * 2 + 1];
            d[nd++] = st_dec2[r * 2];
            v = q;
        }
        if (v >= 10UL) {
            unsigned r = (unsigned)v;
            d[nd++] = st_dec2[r * 2 + 1];
            d[nd++] = st_dec2[r * 2];
        } else {
            d[nd++] = (char)('0' + (int)v);
        }
    }
    while (nd > 0)
        st_ch(d[--nd]);
}

/* left-justified decimal in a field of width w (printf %-<w>lu) */
static void st_u_left(unsigned long v, int w)
{
    unsigned before = st_len;
    st_u(v);
    while ((int)(st_len - before) < w)
        st_ch(' ');
}

static void st_oct(unsigned v)   /* printf %o */
{
    char d[12];
    int nd = 0;
    if (v == 0) {
        d[nd++] = '0';
    } else {
        while (v) {
            d[nd++] = (char)('0' + (v & 7u));
            v >>= 3;
        }
    }
    while (nd > 0)
        st_ch(d[--nd]);
}

static void st_oct3(unsigned v)   /* printf %03o */
{
    st_ch((char)('0' + ((v >> 6) & 7u)));
    st_ch((char)('0' + ((v >> 3) & 7u)));
    st_ch((char)('0' + (v & 7u)));
}

static void st_hex(unsigned v)   /* printf %x */
{
    static const char hx[] = "0123456789abcdef";
    char d[8];
    int nd = 0;
    if (v == 0) {
        d[nd++] = '0';
    } else {
        while (v) {
            d[nd++] = hx[v & 0xFu];
            v >>= 4;
        }
    }
    while (nd > 0)
        st_ch(d[--nd]);
}

static void st_flush(void)
{
    if (st_len) {
        if (write(1, st_buf, st_len) < 0) {}
        st_len = 0;
    }
}

static unsigned long st_blocks(const struct stat *st)
{
    return (unsigned long)((st->st_size + 511UL) / 512UL);
}

static void print_fmt(const char *fmt, const char *name, const struct stat *st)
{
    const char *p;
    st_len = 0;
    for (p = fmt; *p; ++p) {
        if (*p != '%' || !p[1]) {
            st_ch(*p);
            continue;
        }
        ++p;
        switch (*p) {
        case '%': st_ch('%'); break;
        case 'n': st_str(name); break;
        case 's': st_u((unsigned long)st->st_size); break;
        case 'b': st_u(st_blocks(st)); break;
        case 'F': st_str(type_name(st->st_mode)); break;
        case 'a': st_oct((unsigned)(st->st_mode & 0777)); break;
        case 'f': st_hex((unsigned)st->st_mode); break;
        case 'u': st_u((unsigned long)st->st_uid); break;
        case 'g': st_u((unsigned long)st->st_gid); break;
        default:
            st_ch('%');
            st_ch(*p);
            break;
        }
    }
    st_ch('\n');
    st_flush();
}

static void print_default(const char *name, const struct stat *st)
{
    unsigned m = (unsigned)(st->st_mode & 0777);
    st_len = 0;
    st_str("  File: ");
    st_str(name);
    st_ch('\n');
    st_str("  Size: ");
    st_u_left((unsigned long)st->st_size, 10);
    st_str(" Blocks: ");
    st_u_left(st_blocks(st), 6);
    st_ch(' ');
    st_str(type_name(st->st_mode));
    st_ch('\n');
    st_str("Access: (0");
    st_oct3(m);
    st_ch('/');
    st_ch(S_ISDIR(st->st_mode) ? 'd' : S_ISCHR(st->st_mode) ? 'c' : '-');
    st_ch((m & 0400) ? 'r' : '-');
    st_ch((m & 0200) ? 'w' : '-');
    st_ch((m & 0100) ? 'x' : '-');
    st_ch((m & 0040) ? 'r' : '-');
    st_ch((m & 0020) ? 'w' : '-');
    st_ch((m & 0010) ? 'x' : '-');
    st_ch((m & 0004) ? 'r' : '-');
    st_ch((m & 0002) ? 'w' : '-');
    st_ch((m & 0001) ? 'x' : '-');
    st_str(")  Uid: ");
    st_u((unsigned long)st->st_uid);
    st_str("  Gid: ");
    st_u((unsigned long)st->st_gid);
    st_ch('\n');
    st_flush();
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: stat [-c format] file...\n");
        return 0;
    }
    int c, i, ret = 0;
    const char *fmt = NULL;
    struct stat st;

    while ((c = getopt(argc, argv, "c:")) != -1) {
        switch (c) {
        case 'c': fmt = optarg; break;
        default:
            fprintf(stderr, "usage: stat [-c format] file...\n");
            return 1;
        }
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: stat [-c format] file...\n");
        return 1;
    }
    for (i = optind; i < argc; ++i) {
        if (stat(argv[i], &st) < 0) {
            fprintf(stderr, "stat: cannot stat '%s': %s\n", argv[i], strerror(errno));
            ret = 1;
            continue;
        }
        if (fmt)
            print_fmt(fmt, argv[i], &st);
        else
            print_default(argv[i], &st);
    }
    return ret;
}

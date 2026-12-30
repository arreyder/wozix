/* hexdump -- display file contents in hexadecimal, decimal, octal, or ASCII
 *   hexdump [-C | -b | -c | -d | -o | -x] [-v] [-n length] [-s offset] [file...]
 * Default format (no mode flag) is -x (two-byte hex), matching BSD/util-linux.
 * Uses maux_set_binary(0, 1) so piped binary bytes are shown verbatim. */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __mos__
#include <maux.h>
#elif defined(__CC65__)
#include <maux.h>
#else
static int maux_set_binary(int fd, int on) { (void)fd; (void)on; return 0; }
#endif

enum {
    MODE_DEF = 0,
    MODE_X,
    MODE_C,
    MODE_B,
    MODE_CH,
    MODE_D,
    MODE_O
};

static int mode = MODE_DEF;
static int verbose = 0;
static long max_len = -1;
static unsigned long skip_off = 0;

/* A2-1696: one buffered row builder.  The old row path called printf() per
 * field -- the format string is re-parsed for every 2-byte group and every
 * byte, with a per-character ministdio push and a guest write() per 64 bytes.
 * The row is now built in a 128-byte buffer with direct digit emission and
 * flushed with one write(); see scripts/bench-userland-cycles.py. */
static const char hexd[17] = "0123456789abcdef";
static const char dec2[201] =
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
/* A2-1763: row buffer grown to 512 bytes so consecutive rows accumulate
 * into one write(); every print_row form is <128 bytes, and rb_ch flushes
 * at capacity, so the per-character bounds check is gone from the hot path. */
static char rowbuf[512];
static unsigned rowlen;

static void rb_flush(void);

static void rb_ch(int c)
{
    if (rowlen == sizeof rowbuf)
        rb_flush();
    rowbuf[rowlen++] = (char)c;
}

static void rb_s(const char *s)
{
    /* A2-1763: direct stores; short literals never approach capacity
     * because rb_ch flushes at 512 and row forms are <128 bytes. */
    while (*s) {
        if (rowlen == sizeof rowbuf)
            rb_flush();
        rowbuf[rowlen++] = *s++;
    }
}

/* A2-1763: pad run without a per-character call (short rows in the
 * all-modes workload spend most of their bytes here). */
static void rb_pad(int n)
{
    while (n > 0) {
        int room, take, i;
        if (rowlen == sizeof rowbuf)
            rb_flush();
        room = (int)sizeof rowbuf - (int)rowlen;
        take = n < room ? n : room;
        for (i = 0; i < take; ++i)
            rowbuf[rowlen++] = ' ';
        n -= take;
    }
}

/* fixed-width hex, lowercase, zero padded.  A2-1763: constant shifts
 * instead of a variable (i*4) shift per digit. */
static void rb_hexw(unsigned v, int digits)
{
    if (digits == 4) {
        rb_ch(hexd[(v >> 12) & 0xF]);
        rb_ch(hexd[(v >> 8) & 0xF]);
        rb_ch(hexd[(v >> 4) & 0xF]);
        rb_ch(hexd[v & 0xF]);
    } else {
        rb_ch(hexd[(v >> 4) & 0xF]);
        rb_ch(hexd[v & 0xF]);
    }
}

/* minimum-width hex (at least min digits), for the row offset */
static void rb_hexmin(unsigned long v, int min)
{
    int n = 1, i;
    unsigned long t = v;
    while (t >= 16UL) {
        t >>= 4;
        ++n;
    }
    if (n < min)
        n = min;
    if (n == 7 && v < 0x1000000UL) {
        rb_ch(hexd[(v >> 24) & 0xF]);
        rb_ch(hexd[(v >> 20) & 0xF]);
        rb_ch(hexd[(v >> 16) & 0xF]);
        rb_ch(hexd[(v >> 12) & 0xF]);
        rb_ch(hexd[(v >> 8) & 0xF]);
        rb_ch(hexd[(v >> 4) & 0xF]);
        rb_ch(hexd[v & 0xF]);
        return;
    }
    if (n == 8 && v < 0x10000000UL) {
        rb_ch(hexd[(v >> 28) & 0xF]);
        rb_ch(hexd[(v >> 24) & 0xF]);
        rb_ch(hexd[(v >> 20) & 0xF]);
        rb_ch(hexd[(v >> 16) & 0xF]);
        rb_ch(hexd[(v >> 12) & 0xF]);
        rb_ch(hexd[(v >> 8) & 0xF]);
        rb_ch(hexd[(v >> 4) & 0xF]);
        rb_ch(hexd[v & 0xF]);
        return;
    }
    for (i = n - 1; i >= 0; --i)
        rb_ch(hexd[(v >> (i * 4)) & 0xF]);
}

static void rb_oct(unsigned v, int digits)
{
    if (digits == 3) {
        rb_ch((char)('0' + ((v >> 6) & 7)));
        rb_ch((char)('0' + ((v >> 3) & 7)));
        rb_ch((char)('0' + (v & 7)));
    } else {
        int i;
        for (i = digits - 1; i >= 0; --i)
            rb_ch((char)('0' + ((v >> (i * 3)) & 7)));
    }
}

/* zero-padded decimal for a 16-bit value (two digits per 100-division) */
static void rb_dec(unsigned v, int digits)
{
    /* A2-1763: the only call site passes digits==5 over a 16-bit word:
     * one /100 split into a 3-digit head and a 2-digit pair-table tail. */
    if (digits == 5) {
        unsigned q = v / 100u;
        unsigned r = v - q * 100u;
        unsigned h = q / 100u;
        unsigned qm = q - h * 100u;
        rb_ch((char)('0' + (int)h));
        rb_ch(dec2[qm * 2]);
        rb_ch(dec2[qm * 2 + 1]);
        rb_ch(dec2[r * 2]);
        rb_ch(dec2[r * 2 + 1]);
        return;
    }
    int n = 0, i;
    char t[8];
    while (v >= 100u) {
        unsigned q = v / 100u;
        unsigned r = v - q * 100u;
        t[n++] = dec2[r * 2 + 1];
        t[n++] = dec2[r * 2];
        v = q;
    }
    if (v >= 10u) {
        t[n++] = dec2[v * 2 + 1];
        t[n++] = dec2[v * 2];
    } else {
        t[n++] = (char)('0' + (int)v);
    }
    for (i = n; i < digits; ++i)
        rb_ch('0');
    while (n > 0)
        rb_ch(t[--n]);
}

static void rb_flush(void)
{
    if (rowlen) {
        ssize_t w = write(1, rowbuf, rowlen);
        (void)w;                /* failures are ignored, as the old ferror-free return did */
        rowlen = 0;
    }
}

static void print_row(unsigned long off, const unsigned char *b, int n)
{
    int i;
    if (mode == MODE_C) {
        rb_hexmin(off, 8);
        rb_ch(' ');
        for (i = 0; i < 16; ++i) {
            if (i == 8)
                rb_ch(' ');
            if (i < n) {
                rb_ch(' ');
                rb_hexw(b[i], 2);
            } else {
                rb_s("   ");
            }
        }
        rb_s("  |");
        for (i = 0; i < n; ++i)
            rb_ch((b[i] >= 0x20 && b[i] <= 0x7E) ? (int)b[i] : '.');
        rb_s("|\n");
        return;
    }

    rb_hexmin(off, 7);
    if (mode == MODE_B) {
        for (i = 0; i < n; ++i) {
            rb_ch(' ');
            rb_oct(b[i], 3);
        }
    } else if (mode == MODE_CH) {
        for (i = 0; i < n; ++i) {
            unsigned char c = b[i];
            switch (c) {
            case '\0': rb_s("  \\0"); break;
            case '\a': rb_s("  \\a"); break;
            case '\b': rb_s("  \\b"); break;
            case '\t': rb_s("  \\t"); break;
            case '\n': rb_s("  \\n"); break;
            case '\v': rb_s("  \\v"); break;
            case '\f': rb_s("  \\f"); break;
            case '\r': rb_s("  \\r"); break;
            default:
                if (c >= 0x20 && c <= 0x7E) {
                    rb_s("   ");
                    rb_ch(c);
                } else {
                    rb_ch(' ');
                    rb_oct(c, 3);
                }
                break;
            }
        }
    } else if (mode == MODE_DEF) {
        /* A2-1763: mode dispatch hoisted out of the per-group loop */
        for (i = 0; i < n; i += 2) {
            unsigned w = b[i] | ((i + 1 < n) ? ((unsigned)b[i + 1] << 8) : 0U);
            rb_ch(' ');
            rb_hexw(w, 4);
        }
    } else if (mode == MODE_X) {
        for (i = 0; i < n; i += 2) {
            unsigned w = b[i] | ((i + 1 < n) ? ((unsigned)b[i + 1] << 8) : 0U);
            rb_s("    ");
            rb_hexw(w, 4);
        }
    } else if (mode == MODE_D) {
        for (i = 0; i < n; i += 2) {
            unsigned w = b[i] | ((i + 1 < n) ? ((unsigned)b[i + 1] << 8) : 0U);
            rb_s("   ");
            rb_dec(w, 5);
        }
    } else {
        for (i = 0; i < n; i += 2) {
            unsigned w = b[i] | ((i + 1 < n) ? ((unsigned)b[i + 1] << 8) : 0U);
            rb_s("  ");
            rb_oct(w, 6);
        }
    }
    /* util-linux pads short rows to the full 16-byte column width */
    if (n < 16) {
        int pad;
        if (mode == MODE_B || mode == MODE_CH)
            pad = (16 - n) * 4;
        else
            pad = (8 - (n + 1) / 2) * (mode == MODE_DEF ? 5 : 8);
        rb_pad(pad);
    }
    rb_ch('\n');
    /* A2-1763: no per-row flush; rows accumulate in rowbuf and main
     * flushes once at exit (rb_ch flushes at capacity). */
}

struct reader {
    char **files;
    int nfiles;
    int idx;
    int fd;
    int err;
    /* A2-1763: buffered read-ahead.  The old reader issued one read()
     * per 16-byte row (and short reads could split rows further); rows
     * are now sliced out of one buffered read.  A2-3895
     * (P0-FS-THROUGHPUT-OPT Slice 6): 256 B -> 2048 B read-ahead. */
    unsigned char buf[2048];
    int bpos, blen;
};

static int next_file(struct reader *r)
{
    if (r->fd > 0) {
        close(r->fd);
        r->fd = -1;
    }
    while (r->idx < r->nfiles) {
        const char *p = r->files[r->idx++];
        if (strcmp(p, "-") == 0) {
            maux_set_binary(0, 1);
            r->fd = 0;
            return 1;
        }
        r->fd = open(p, O_RDONLY);
        if (r->fd >= 0)
            return 1;
        fprintf(stderr, "hexdump: %s: %s\n", p, strerror(errno));
        r->err = 1;
    }
    return 0;
}

static int read_chunk(struct reader *r, unsigned char *dst, int want)
{
    int got = 0;
    while (got < want) {
        int n;
        if (r->bpos < r->blen) {
            int avail = r->blen - r->bpos;
            int take = want - got < avail ? want - got : avail;
            memcpy(dst + got, r->buf + r->bpos, (size_t)take);
            r->bpos += take;
            got += take;
            continue;
        }
        r->bpos = r->blen = 0;
        if (r->fd < 0) {
            if (!next_file(r))
                break;
        }
        n = read(r->fd, r->buf, (unsigned)sizeof r->buf);
        if (n < 0) {
            fprintf(stderr, "hexdump: read error: %s\n", strerror(errno));
            r->err = 1;
            if (r->fd > 0)
                close(r->fd);
            r->fd = -1;
            continue;
        }
        if (n == 0) {
            if (r->fd > 0)
                close(r->fd);
            r->fd = -1;
            if (r->nfiles == 0)
                break;
            continue;
        }
        r->blen = n;
    }
    return got;
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: hexdump [-Cbcxdov] [-n len] [-s skip] [file...]\n");
        return 0;
    }
    int c;
    static struct reader r;   /* static: the 2048-byte lookahead stays off the soft stack */
    unsigned char row[16], prev[16];
    int have_prev = 0, starred = 0;
    unsigned long off = 0, rem_skip;
    long left;
    int any = 0;   /* A2-1819: any consumed byte -> trailing offset line */

    while ((c = getopt(argc, argv, "Cbcxdovn:s:")) != -1) {
        switch (c) {
        case 'C': mode = MODE_C; break;
        case 'b': mode = MODE_B; break;
        case 'c': mode = MODE_CH; break;
        case 'x': mode = MODE_X; break;
        case 'd': mode = MODE_D; break;
        case 'o': mode = MODE_O; break;
        case 'v': verbose = 1; break;
        case 'n': max_len = strtol(optarg, NULL, 0); break;
        case 's': skip_off = strtoul(optarg, NULL, 0); break;
        default:
            fprintf(stderr, "usage: hexdump [-Cbcxdov] [-n len] [-s skip] [file...]\n");
            return 1;
        }
    }

    r.files = argv + optind;
    r.nfiles = argc - optind;
    r.idx = 0;
    r.err = 0;
    r.bpos = r.blen = 0;
    if (r.nfiles == 0) {
        maux_set_binary(0, 1);
        r.fd = 0;
    } else {
        r.fd = -1;
    }

    /* Skip initial bytes */
    rem_skip = skip_off;
    while (rem_skip > 0) {
        unsigned char junk[64];
        int chunk = rem_skip > sizeof junk ? (int)sizeof junk : (int)rem_skip;
        int got = read_chunk(&r, junk, chunk);
        if (got == 0)
            break;
        any = 1;
        off += (unsigned long)got;
        rem_skip -= (unsigned long)got;
    }

    left = max_len;
    for (;;) {
        int want = 16, n;
        if (left == 0)
            break;
        if (left > 0 && left < want)
            want = (int)left;
        n = read_chunk(&r, row, want);
        if (n == 0)
            break;
        any = 1;
        if (left > 0)
            left -= n;

        if (!verbose && have_prev && n == 16 && memcmp(row, prev, 16) == 0) {
            if (!starred) {
                rb_s("*\n");
                starred = 1;
            }
        } else {
            print_row(off, row, n);
            memcpy(prev, row, (size_t)n);
            have_prev = (n == 16);
            starred = 0;
        }
        off += (unsigned long)n;
    }

    if (any && max_len != 0) {
        /* A2-1819: host hexdump prints the final offset even when the whole
         * input was consumed by -s (e.g. skip past EOF); gate on "any byte
         * read" (and a dump that is not disabled by -n 0) rather than
         * "position advanced past the skip". */
        rb_hexmin(off, mode == MODE_C ? 8 : 7);
        rb_ch('\n');
    }
    rb_flush();

    if (r.fd > 0)
        close(r.fd);
    return r.err ? 1 : 0;
}

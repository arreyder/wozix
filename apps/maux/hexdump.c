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

static void print_row(unsigned long off, const unsigned char *b, int n)
{
    int i;
    if (mode == MODE_C) {
        printf("%08lx ", off);
        for (i = 0; i < 16; ++i) {
            if (i == 8)
                putchar(' ');
            if (i < n)
                printf(" %02x", b[i]);
            else
                fputs("   ", stdout);
        }
        fputs("  |", stdout);
        for (i = 0; i < n; ++i)
            putchar((b[i] >= 0x20 && b[i] <= 0x7E) ? (int)b[i] : '.');
        fputs("|\n", stdout);
        return;
    }

    printf("%07lx", off);
    if (mode == MODE_B) {
        for (i = 0; i < n; ++i)
            printf(" %03o", b[i]);
    } else if (mode == MODE_CH) {
        for (i = 0; i < n; ++i) {
            unsigned char c = b[i];
            switch (c) {
            case '\0': fputs("  \\0", stdout); break;
            case '\a': fputs("  \\a", stdout); break;
            case '\b': fputs("  \\b", stdout); break;
            case '\t': fputs("  \\t", stdout); break;
            case '\n': fputs("  \\n", stdout); break;
            case '\v': fputs("  \\v", stdout); break;
            case '\f': fputs("  \\f", stdout); break;
            case '\r': fputs("  \\r", stdout); break;
            default:
                if (c >= 0x20 && c <= 0x7E)
                    printf("   %c", c);
                else
                    printf(" %03o", c);
                break;
            }
        }
    } else {
        for (i = 0; i < n; i += 2) {
            unsigned w = b[i] | ((i + 1 < n) ? ((unsigned)b[i + 1] << 8) : 0U);
            if (mode == MODE_DEF)
                printf(" %04x", w);
            else if (mode == MODE_X)
                printf("    %04x", w);
            else if (mode == MODE_D)
                printf("   %05u", w);
            else if (mode == MODE_O)
                printf("  %06o", w);
        }
    }
    /* util-linux pads short rows to the full 16-byte column width */
    if (n < 16) {
        int pad;
        if (mode == MODE_B || mode == MODE_CH)
            pad = (16 - n) * 4;
        else
            pad = (8 - (n + 1) / 2) * (mode == MODE_DEF ? 5 : 8);
        while (pad-- > 0)
            putchar(' ');
    }
    putchar('\n');
}

struct reader {
    char **files;
    int nfiles;
    int idx;
    int fd;
    int err;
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
        if (r->fd < 0) {
            if (!next_file(r))
                break;
        }
        n = read(r->fd, dst + got, (unsigned)(want - got));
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
        got += n;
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
    struct reader r;
    unsigned char row[16], prev[16];
    int have_prev = 0, starred = 0;
    unsigned long off = 0, rem_skip;
    long left;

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
        if (left > 0)
            left -= n;

        if (!verbose && have_prev && n == 16 && memcmp(row, prev, 16) == 0) {
            if (!starred) {
                puts("*");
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

    if (off > skip_off) {
        if (mode == MODE_C)
            printf("%08lx\n", off);
        else
            printf("%07lx\n", off);
    }

    if (r.fd > 0)
        close(r.fd);
    return r.err ? 1 : 0;
}

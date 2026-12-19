/* cut -- select bytes, characters or fields from each line.
 *   cut -b list [-n] [file ...]
 *   cut -c list [file ...]
 *   cut -f list [-d delim] [-s] [file ...]
 *
 * A2-1757: native byte-oriented implementation.  Byte/character mode streams
 * chunked input and emits the requested column ranges with one overlap test
 * per range per segment; field mode reads each line once, splits it with
 * memchr and emits the selected fields with a single delimiter pass.  Output
 * is batched through a 1 KiB buffer.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAXR 64

struct range {
    unsigned long min, max;   /* max == 0 means open-ended */
};

static struct range rng[MAXR];
static int nrng;

static char mode;             /* 'b' byte, 'c' char, 'f' field */
static int sflag;
static unsigned char delim = '\t';

static unsigned char ibuf[1024];
static unsigned char obuf[1024];
static unsigned olen;

static const char usage_text[] =
    "usage: cut -b list [-n] [file ...]\n"
    "       cut -c list [file ...]\n"
    "       cut -f list [-d delim] [-s] [file ...]\n";

static const char *list_name(void)
{
    return mode == 'f' ? "field" : (mode == 'c' ? "character" : "byte");
}

static void die_list(void)
{
    fprintf(stderr, "cut: invalid %s list\n", list_name());
    exit(1);
}

static void add_range(unsigned long a, unsigned long b)
{
    int i, j;
    if (nrng == MAXR) {
        fprintf(stderr, "cut: too many ranges\n");
        exit(1);
    }
    if (!a || (b && b < a))
        die_list();
    rng[nrng].min = a;
    rng[nrng].max = b;
    nrng++;
    for (i = 1; i < nrng; i++) {
        struct range t = rng[i];
        for (j = i - 1; j >= 0; j--) {
            if (rng[j].min > t.min ||
                (rng[j].min == t.min && rng[j].max != 0 &&
                 (t.max == 0 || rng[j].max > t.max)))
                rng[j + 1] = rng[j];
            else
                break;
        }
        rng[j + 1] = t;
    }
    for (i = 1; i < nrng; i++) {
        struct range *p = &rng[i - 1], *q = &rng[i];
        if (p->max == 0 || q->min <= p->max + 1) {
            if (p->max != 0 && (q->max == 0 || q->max > p->max))
                p->max = q->max;
            for (j = i; j + 1 < nrng; j++)
                rng[j] = rng[j + 1];
            nrng--;
            i--;
        }
    }
}

static void parse_list(const char *str)
{
    const char *p = str;
    if (!*str)
        die_list();
    while (*p) {
        char *end;
        unsigned long a = 0, b = 0;
        if (*p != '-') {
            a = strtoul(p, &end, 10);
            p = end;
        } else {
            a = 1;   /* -N selects 1..N */
        }
        if (*p == '-') {
            p++;
            if (*p >= '0' && *p <= '9') {
                b = strtoul(p, &end, 10);
                p = end;
            }
        } else {
            b = a;
        }
        if ((*p && *p != ',') || (*p == ',' && p[1] == '\0'))
            die_list();
        add_range(a, b);
        if (*p == ',')
            p++;
    }
}

static int in_list(unsigned long n)
{
    int i;
    for (i = 0; i < nrng; i++) {
        if (n < rng[i].min)
            return 0;
        if (rng[i].max == 0 || n <= rng[i].max)
            return 1;
    }
    return 0;
}

static void oflush(void)
{
    unsigned off = 0;
    while (off < olen) {
        ssize_t w = write(1, obuf + off, olen - off);
        if (w <= 0) {
            perror("cut: write");
            exit(1);
        }
        off += (unsigned)w;
    }
    olen = 0;
}

static void och(unsigned char c)
{
    if (olen == sizeof obuf)
        oflush();
    obuf[olen++] = c;
}

static void oput(const unsigned char *p, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; i++)
        och(p[i]);
}

/* A2-1816: decode maux text on raw reads (bit 7 set, 0x8D/0x0D -> LF),
 * exactly as rw.c does for fds 0-2 (A2-1782). */
static void mx_decode(unsigned char *p, ssize_t n)
{
    ssize_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)(p[i] & 0x7F);
        p[i] = (unsigned char)(c == '\r' ? '\n' : c);
    }
}

/* ------------------------------------------------------------ byte mode -- */

static void cut_bytes(int fd)
{
    unsigned long col = 0;
    ssize_t rd;
    while ((rd = read(fd, ibuf, sizeof ibuf)) > 0) {
        ssize_t s = 0, i;
        mx_decode(ibuf, rd);
        for (i = 0; i < rd; i++) {
            unsigned long seg;
            int k;
            if (ibuf[i] != '\n')
                continue;
            /* columns col+1 .. col+(i-s) live in [s, i) */
            seg = (unsigned long)(i - s);
            for (k = 0; k < nrng; k++) {
                unsigned long lo = rng[k].min, hi = rng[k].max;
                if (lo <= col)
                    lo = col + 1;
                if (hi == 0 || hi > col + seg)
                    hi = col + seg;
                if (lo <= hi)
                    oput(ibuf + s + (lo - col - 1), (unsigned)(hi - lo + 1));
            }
            och('\n');
            col = 0;
            s = i + 1;
            (void)seg;
        }
        if (s < rd) {
            unsigned long seg = (unsigned long)(rd - s);
            int k;
            for (k = 0; k < nrng; k++) {
                unsigned long lo = rng[k].min, hi = rng[k].max;
                if (lo <= col)
                    lo = col + 1;
                if (hi == 0 || hi > col + seg)
                    hi = col + seg;
                if (lo <= hi)
                    oput(ibuf + s + (lo - col - 1), (unsigned)(hi - lo + 1));
            }
            col += seg;
        }
    }
    if (col > 0)
        och('\n');   /* an unterminated last line still gets one */
}

/* ----------------------------------------------------------- field mode -- */

static unsigned char rbuf[1024];
static unsigned rlen, rpos;

static int rf_byte(int fd)
{
    if (rpos == rlen) {
        ssize_t rd = read(fd, rbuf, sizeof rbuf);
        if (rd <= 0)
            return -1;
        mx_decode(rbuf, rd);
        rlen = (unsigned)rd;
        rpos = 0;
    }
    return rbuf[rpos++];
}

static unsigned char *line;
static unsigned line_cap;

/* A2-1833 trial: assemble the line in whole runs (memchr + memcpy per
 * chunk segment) instead of a per-byte store. */
static void line_room(unsigned need)
{
    if (need > 0x8000U) {
        fprintf(stderr, "cut: line too long\n");
        exit(1);
    }
    if (need > line_cap) {
        unsigned cap = line_cap ? line_cap : 256;
        unsigned char *np;
        while (cap < need)
            cap *= 2;
        np = realloc(line, cap);
        if (!np) {
            fprintf(stderr, "cut: out of memory\n");
            exit(1);
        }
        line = np;
        line_cap = cap;
    }
}

/* read one line into `line`; returns its length (without the newline) or -1
 * at end of input.  *had_nl reports whether a newline terminated it. */
static ssize_t read_line(int fd, int *had_nl)
{
    unsigned n = 0;
    for (;;) {
        unsigned char *nl;
        unsigned run;
        if (rpos == rlen) {
            ssize_t rd = read(fd, rbuf, sizeof rbuf);
            if (rd <= 0) {
                *had_nl = 0;
                return n ? (ssize_t)n : -1;
            }
            mx_decode(rbuf, rd);
            rlen = (unsigned)rd;
            rpos = 0;
        }
        nl = (unsigned char *)memchr(rbuf + rpos, '\n',
                                     (size_t)(rlen - rpos));
        if (!nl) {
            run = rlen - rpos;
            line_room(n + run);
            memcpy(line + n, rbuf + rpos, run);
            n += run;
            rpos = rlen;
            continue;
        }
        run = (unsigned)(nl - (rbuf + rpos));
        if (run) {
            line_room(n + run);
            memcpy(line + n, rbuf + rpos, run);
            n += run;
        }
        rpos += run + 1;
        *had_nl = 1;
        return (ssize_t)n;
    }
}

static void cut_fields(int fd)
{
    for (;;) {
        int had_nl;
        ssize_t len = read_line(fd, &had_nl);
        unsigned char *d;
        if (len < 0)
            return;
        /* A2-1816: len 0 means `line` may still be NULL (no character has
         * ever been stored); memchr(NULL, c, 0) is UB. */
        d = len ? (unsigned char *)memchr(line, delim, (size_t)len) : NULL;
        if (!d) {
            /* no delimiter: the whole line passes through unless -s */
            if (!sflag) {
                oput(line, (unsigned)len);
                och('\n');
            }
        } else {
            unsigned long fn = 1;
            unsigned pos = 0;
            int first = 1;
            while (pos <= (unsigned)len) {
                unsigned char *e = (unsigned char *)memchr(line + pos, delim,
                                                           (size_t)len - pos);
                unsigned end = e ? (unsigned)(e - line) : (unsigned)len;
                if (in_list(fn)) {
                    if (!first)
                        och(delim);
                    oput(line + pos, end - pos);
                    first = 0;
                }
                fn++;
                if (!e)
                    break;
                pos = end + 1;
            }
            och('\n');
        }
    }
}

int main(int argc, char *argv[])
{
    int i;
    int rc = 0;
    char seen_mode = 0;

    /* the library entry may be re-entered by test harnesses: a fresh
     * invocation starts with no list, no squeeze and the default tab */
    nrng = 0;
    mode = 0;
    sflag = 0;
    delim = '\t';
    olen = 0;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs(usage_text, stdout);
        return 0;
    }

    for (i = 1; i < argc; i++) {
        char *a = argv[i];
        if (a[0] != '-' || a[1] == '\0')
            break;
        if (!strcmp(a, "--"))
            break;
        if (!strcmp(a, "--bytes") || !strcmp(a, "--characters") ||
            !strcmp(a, "--fields")) {
            if (i + 1 >= argc) {
                fputs(usage_text, stderr);
                return 1;
            }
            if (seen_mode) {
                fprintf(stderr, "cut: only one type of list may be specified\n");
                return 1;
            }
            seen_mode = 1;
            mode = a[2] == 'b' ? 'b' : (a[2] == 'c' ? 'c' : 'f');
            parse_list(argv[++i]);
            continue;
        }
        if (!strcmp(a, "--delimiter")) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0' || argv[i + 1][1] != '\0') {
                fprintf(stderr, "cut: the delimiter must be a single character\n");
                return 1;
            }
            delim = (unsigned char)argv[++i][0];
            continue;
        }
        if (!strcmp(a, "--only-delimited")) {
            sflag = 1;
            continue;
        }
        {
            char *p;
            for (p = a + 1; *p; p++) {
                switch (*p) {
                case 'b':
                case 'c':
                case 'f':
                    if (seen_mode) {
                        fprintf(stderr, "cut: only one type of list may be specified\n");
                        return 1;
                    }
                    seen_mode = 1;
                    mode = *p;
                    if (!p[1]) {
                        if (i + 1 >= argc) {
                            fputs(usage_text, stderr);
                            return 1;
                        }
                        parse_list(argv[++i]);
                    } else {
                        parse_list(p + 1);
                        p += strlen(p) - 1;
                    }
                    break;
                case 'd':
                    if (!p[1]) {
                        if (i + 1 >= argc) {
                            fputs(usage_text, stderr);
                            return 1;
                        }
                        if (argv[i + 1][0] == '\0' || argv[i + 1][1] != '\0') {
                            fprintf(stderr, "cut: the delimiter must be a single character\n");
                            return 1;
                        }
                        delim = (unsigned char)argv[++i][0];
                        p = a + strlen(a) - 1;
                    } else {
                        if (p[2] != '\0') {
                            fprintf(stderr, "cut: the delimiter must be a single character\n");
                            return 1;
                        }
                        delim = (unsigned char)p[1];
                        p++;
                    }
                    break;
                case 's':
                    sflag = 1;
                    break;
                case 'n':
                    break;   /* bytes are characters here */
                default:
                    fprintf(stderr, "cut: invalid option -- %c\n", *p);
                    fputs(usage_text, stderr);
                    return 1;
                }
                if (mode && !p[1])
                    break;
            }
        }
    }

    if (!mode || nrng == 0) {
        fputs(usage_text, stderr);
        return 1;
    }

    if (i >= argc) {
        if (mode == 'f')
            cut_fields(0);
        else
            cut_bytes(0);
    } else {
        for (; i < argc; i++) {
            int fd;
            if (!strcmp(argv[i], "-"))
                fd = 0;
            else {
                fd = open(argv[i], O_RDONLY);
                if (fd < 0) {
                    fprintf(stderr, "cut: %s: %s\n", argv[i], strerror(errno));
                    rc = 1;
                    continue;
                }
            }
            if (mode == 'f')
                cut_fields(fd);
            else
                cut_bytes(fd);
            if (fd != 0)
                close(fd);
        }
    }
    oflush();
    return rc;
}

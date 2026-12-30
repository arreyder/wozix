/* paste -- merge lines of files.
 *   paste [-s] [-d list] file ...
 *
 * A2-1771: native byte-oriented implementation.  Inputs are opened up front,
 * read over 1 KiB chunks into per-file growable line buffers, and one row
 * (parallel mode) or one file (serial mode) is emitted per pass through a
 * 1 KiB output buffer.  -d accepts a cyclic list with \n, \t, \r, \\ and \0
 * escapes (\0 = no delimiter at that position).
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAXD 128
#define MAXF 16
#define RBUF 512

struct reader {
    unsigned char buf[RBUF];
    unsigned len, pos;
};

struct src {
    int fd;
    const char *name;
    struct reader *r;           /* - operands share the stdin reader */
    unsigned char *line;
    unsigned cap;
    int eof;
};

static struct reader stdin_reader;
static struct reader filereader[MAXF];

static int seqflag;
static unsigned char delim[MAXD];
static unsigned ndelim = 1;

static struct src src[MAXF];
static int nsrc;

static unsigned char obuf[1024];
static unsigned olen;

static const char usage_text[] =
    "usage: paste [-s] [-d list] file ...\n"
    "  -s  paste one file at a time instead of in parallel\n"
    "  -d  cyclic list of delimiters (default tab)\n";

static void oflush(void)
{
    unsigned off = 0;
    while (off < olen) {
        ssize_t w = write(1, obuf + off, olen - off);
        if (w <= 0) {
            perror("paste: write");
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

static void parse_delim(const char *s)
{
    ndelim = 0;
    while (*s) {
        unsigned char c;
        if (s[0] == '\\' && s[1]) {
            s++;
            switch (*s) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case '\\': c = '\\'; break;
            case '0': c = '\0'; break;
            default: c = (unsigned char)*s; break;
            }
        } else {
            c = (unsigned char)*s;
        }
        if (ndelim < MAXD)
            delim[ndelim++] = c;
        s++;
    }
    if (!ndelim) {
        fprintf(stderr, "paste: empty delimiter list\n");
        exit(1);
    }
}

/* --------------------------------------------------------------- input -- */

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

static int rf_byte(struct src *s)
{
    struct reader *r = s->r;
    if (r->pos == r->len) {
        ssize_t rd = read(s->fd, r->buf, sizeof r->buf);
        if (rd <= 0)
            return -1;
        mx_decode(r->buf, rd);
        r->len = (unsigned)rd;
        r->pos = 0;
    }
    return r->buf[r->pos++];
}

/* A2-1837: grow the line buffer once per run (the A2-1833 cut shape). */
static void line_room(struct src *s, unsigned need)
{
    if (need > 0x8000U) {
        fprintf(stderr, "paste: line too long\n");
        exit(1);
    }
    if (need > s->cap) {
        unsigned cap = s->cap ? s->cap : 256;
        unsigned char *nl;
        while (cap < need)
            cap *= 2;
        nl = realloc(s->line, cap);
        if (!nl) {
            fprintf(stderr, "paste: out of memory\n");
            exit(1);
        }
        s->line = nl;
        s->cap = cap;
    }
}

/* read one line (newline excluded) into s->line; -1 at end */
static ssize_t read_line(struct src *s)
{
    struct reader *r = s->r;
    unsigned n = 0;
    for (;;) {
        unsigned char *nl;
        unsigned run;
        if (r->pos == r->len) {
            ssize_t rd = read(s->fd, r->buf, sizeof r->buf);
            if (rd <= 0) {
                s->eof = 1;
                return n ? (ssize_t)n : -1;
            }
            mx_decode(r->buf, rd);
            r->len = (unsigned)rd;
            r->pos = 0;
        }
        nl = (unsigned char *)memchr(r->buf + r->pos, '\n',
                                     (size_t)(r->len - r->pos));
        if (!nl) {
            run = r->len - r->pos;
            line_room(s, n + run);
            memcpy(s->line + n, r->buf + r->pos, run);
            n += run;
            r->pos = r->len;
            continue;
        }
        run = (unsigned)(nl - (r->buf + r->pos));
        if (run) {
            line_room(s, n + run);
            memcpy(s->line + n, r->buf + r->pos, run);
            n += run;
        }
        r->pos += run + 1;
        return (ssize_t)n;
    }
}

static void emit_delim(unsigned k)
{
    unsigned char d = delim[k % ndelim];
    if (d)
        och(d);
}

static void paste_parallel(void)
{
    int i;
    for (;;) {
        int any = 0;
        ssize_t len[MAXF];
        for (i = 0; i < nsrc; i++) {
            if (src[i].eof) {
                len[i] = -1;
                continue;
            }
            len[i] = read_line(&src[i]);
            if (len[i] >= 0)
                any = 1;
        }
        if (!any)
            return;
        for (i = 0; i < nsrc; i++) {
            if (i)
                emit_delim((unsigned)(i - 1));
            if (len[i] >= 0)
                oput(src[i].line, (unsigned)len[i]);
        }
        och('\n');
    }
}

static void paste_serial(void)
{
    int i;
    for (i = 0; i < nsrc; i++) {
        unsigned k = 0;
        int first = 1;
        for (;;) {
            ssize_t len = read_line(&src[i]);
            if (len < 0)
                break;
            if (!first)
                emit_delim(k++);
            oput(src[i].line, (unsigned)len);
            first = 0;
        }
        och('\n');
    }
}

static char *operand[MAXF];

int main(int argc, char *argv[])
{
    int i, rc = 0;
    int noperand = 0;
    int endopts = 0;

    seqflag = 0;
    ndelim = 1;
    delim[0] = '\t';
    nsrc = 0;
    olen = 0;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs(usage_text, stdout);
        return 0;
    }

    /* GNU getopt permutes: options may follow operands */
    for (i = 1; i < argc; i++) {
        char *a = argv[i];
        if (endopts || a[0] != '-' || a[1] == '\0') {
            if (noperand == MAXF) {
                fprintf(stderr, "paste: too many files\n");
                return 1;
            }
            operand[noperand++] = a;
            continue;
        }
        if (!strcmp(a, "--")) {
            endopts = 1;
            continue;
        }
        if (!strcmp(a, "--serial")) { seqflag = 1; continue; }
        if (!strcmp(a, "--delimiters")) {
            if (i + 1 >= argc) {
                fputs(usage_text, stderr);
                return 1;
            }
            parse_delim(argv[++i]);
            continue;
        }
        {
            char *p;
            for (p = a + 1; *p; p++) {
                switch (*p) {
                case 's': seqflag = 1; break;
                case 'd':
                    if (p[1]) {
                        parse_delim(p + 1);
                        p += strlen(p) - 1;
                    } else if (i + 1 < argc) {
                        parse_delim(argv[++i]);
                        p = a + strlen(a) - 1;
                    } else {
                        fputs(usage_text, stderr);
                        return 1;
                    }
                    break;
                default:
                    fprintf(stderr, "paste: invalid option -- %c\n", *p);
                    fputs(usage_text, stderr);
                    return 1;
                }
            }
        }
    }

    if (noperand == 0) {
        /* no operands behaves as a single stdin input */
        if (noperand == MAXF) {
            fprintf(stderr, "paste: too many files\n");
            return 1;
        }
        operand[noperand++] = "-";
    }

    /* open every input before producing output */
    for (i = 0; i < noperand; i++) {
        int fd;
        if (!strcmp(operand[i], "-")) {
            fd = 0;
            src[nsrc].r = &stdin_reader;
        } else {
            fd = open(operand[i], O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "paste: %s: %s\n", operand[i], strerror(errno));
                return 1;
            }
            filereader[nsrc].len = filereader[nsrc].pos = 0;
            src[nsrc].r = &filereader[nsrc];
        }
        src[nsrc].fd = fd;
        src[nsrc].name = operand[i];
        src[nsrc].line = NULL;
        src[nsrc].cap = 0;
        src[nsrc].eof = 0;
        nsrc++;
    }

    if (seqflag)
        paste_serial();
    else
        paste_parallel();

    for (i = 0; i < nsrc; i++)
        if (src[i].fd != 0)
            close(src[i].fd);
    oflush();
    return rc;
}

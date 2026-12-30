/* wc -- print newline, word and byte counts.
 *   wc [-c | -m] [-lw] [file ...]
 *
 * A2-1771: native byte-oriented implementation.  One pass over 1 KiB chunks
 * with a table-driven whitespace test, counts staged per input and formatted
 * with a direct integer formatter (no printf).  -m counts bytes here (the
 * byte-oriented port): under LC_ALL=C that is what the POSIX oracle counts.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAXF 64

static int lflag, wflag, cflag, mflag;

struct res {
    const char *name;   /* NULL for stdin without an operand */
    unsigned long bytes, chars, lines, words;
};

static struct res res[MAXF];
static int nres;

static const char usage_text[] =
    "usage: wc [-c | -m] [-lw] [file ...]\n"
    "  -c  count bytes        -m  count characters\n"
    "  -l  count newlines     -w  count words\n";

static unsigned char ibuf[1024];
static unsigned char obuf[1024];
static unsigned olen;

static void oflush(void)
{
    unsigned off = 0;
    while (off < olen) {
        ssize_t w = write(1, obuf + off, olen - off);
        if (w <= 0) {
            perror("wc: write");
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

static void ospaces(unsigned n)
{
    while (n--)
        och(' ');
}

/* right-aligned unsigned decimal, no printf */
static void ofmt(unsigned long v, unsigned width)
{
    char d[12];
    unsigned n = 0, pad;
    do {
        d[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    pad = width > n ? width - n : 0;
    ospaces(pad);
    while (n)
        och((unsigned char)d[--n]);
}

static int is_space(unsigned char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

/* A2-1816/A2-1831: decode maux text on raw reads (bit 7 set, 0x8D/0x0D
 * -> LF), exactly as rw.c does for fds 0-2 (A2-1782).  A card text file
 * reaches a fd>=3 open() as ProDOS storage bytes; without this the counts
 * (and the -m/word classes) differ from the same bytes on a pipe. */
static void mx_decode(unsigned char *p, ssize_t n)
{
    ssize_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)(p[i] & 0x7F);
        p[i] = (unsigned char)(c == '\r' ? '\n' : c);
    }
}

static void count_stream(int fd, struct res *r)
{
    ssize_t rd;
    int inword = 0;
    while ((rd = read(fd, ibuf, sizeof ibuf)) > 0) {
        ssize_t i;
        mx_decode(ibuf, rd);
        for (i = 0; i < rd; i++) {
            unsigned char c = ibuf[i];
            r->bytes++;
            r->chars++;
            if (c == '\n')
                r->lines++;
            if (is_space(c)) {
                if (inword) {
                    r->words++;
                    inword = 0;
                }
            } else {
                inword = 1;
            }
        }
    }
    if (inword)
        r->words++;
}

static char *operand[MAXF];

static unsigned digits(unsigned long v)
{
    unsigned n = 1;
    while (v >= 10) {
        v /= 10;
        n++;
    }
    return n;
}

int main(int argc, char *argv[])
{
    int i;
    int rc = 0;
    int noargs, has_file = 0, saw_stdin = 0;
    int noperand = 0, endopts = 0;

    lflag = wflag = cflag = mflag = 0;
    nres = 0;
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
                fprintf(stderr, "wc: too many files\n");
                return 1;
            }
            operand[noperand++] = a;
            continue;
        }
        if (!strcmp(a, "--")) {
            endopts = 1;
            continue;
        }
        if (!strcmp(a, "--bytes")) { cflag = 1; continue; }
        if (!strcmp(a, "--chars")) { mflag = 1; continue; }
        if (!strcmp(a, "--lines")) { lflag = 1; continue; }
        if (!strcmp(a, "--words")) { wflag = 1; continue; }
        {
            char *p;
            for (p = a + 1; *p; p++) {
                switch (*p) {
                case 'c': cflag = 1; break;
                case 'm': mflag = 1; break;
                case 'l': lflag = 1; break;
                case 'w': wflag = 1; break;
                default:
                    fprintf(stderr, "wc: invalid option -- %c\n", *p);
                    fputs(usage_text, stderr);
                    return 1;
                }
            }
        }
    }
    if (!lflag && !wflag && !cflag && !mflag) {
        lflag = wflag = cflag = 1;
    }

    noargs = (noperand == 0);
    for (i = 0; i < noperand; i++) {
        int fd;
        const char *name = operand[i];
        if (!strcmp(operand[i], "-")) {
            fd = 0;
            saw_stdin = 1;
        } else {
            fd = open(operand[i], O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "wc: %s: %s\n", operand[i], strerror(errno));
                rc = 1;
                continue;
            }
            has_file = 1;
        }
        if (nres == MAXF) {
            fprintf(stderr, "wc: too many files\n");
            return 1;
        }
        res[nres].name = name;
        res[nres].bytes = res[nres].chars = 0;
        res[nres].lines = res[nres].words = 0;
        count_stream(fd, &res[nres]);
        nres++;
        if (fd != 0)
            close(fd);
    }
    if (nres == 0 && noargs) {
        res[0].name = NULL;
        res[0].bytes = res[0].chars = 0;
        res[0].lines = res[0].words = 0;
        count_stream(0, &res[0]);
        nres = 1;
    }
    {   /* A2-1831: the host GNU-compatible oracle pads to width 7 when a
         * stdin operand is mixed with other operands (even for a single
         * field), and when stdin alone carries several counts. */
        struct res tot = { NULL, 0, 0, 0, 0 };
        unsigned nfields = (lflag ? 1 : 0) + (wflag ? 1 : 0) +
                           (cflag ? 1 : 0) + (mflag ? 1 : 0);
        unsigned width = 1;
        int k;
        for (k = 0; k < nres; k++) {
            unsigned w;
            if (lflag) { w = digits(res[k].lines); if (w > width) width = w; }
            if (wflag) { w = digits(res[k].words); if (w > width) width = w; }
            if (cflag) { w = digits(res[k].bytes); if (w > width) width = w; }
            if (mflag) { w = digits(res[k].chars); if (w > width) width = w; }
        }
        if (noperand > 1) {
            tot.lines = tot.words = tot.bytes = tot.chars = 0;
            for (k = 0; k < nres; k++) {
                tot.lines += res[k].lines;
                tot.words += res[k].words;
                tot.bytes += res[k].bytes;
                tot.chars += res[k].chars;
            }
            if (lflag) { unsigned w = digits(tot.lines); if (w > width) width = w; }
            if (wflag) { unsigned w = digits(tot.words); if (w > width) width = w; }
            if (cflag) { unsigned w = digits(tot.bytes); if (w > width) width = w; }
            if (mflag) { unsigned w = digits(tot.chars); if (w > width) width = w; }
        }
        if ((saw_stdin && noperand > 1) ||
            (!has_file && nres > 0 && nfields > 1))
            width = 7;   /* nres>0: all-failed operands stay unpadded */

        for (k = 0; k < nres; k++) {
            int first = 1;
            if (lflag) { ofmt(res[k].lines, width); first = 0; }
            if (wflag) { if (!first) och(' '); ofmt(res[k].words, width); first = 0; }
            if (cflag) { if (!first) och(' '); ofmt(res[k].bytes, width); first = 0; }
            if (mflag) { if (!first) och(' '); ofmt(res[k].chars, width); first = 0; }
            if (res[k].name) {
                och(' ');
                /* names are plain argv bytes */
                {
                    const char *p = res[k].name;
                    while (*p)
                        och((unsigned char)*p++);
                }
            }
            och('\n');
        }
        if (noperand > 1) {
            int first = 1;
            if (lflag) { ofmt(tot.lines, width); first = 0; }
            if (wflag) { if (!first) och(' '); ofmt(tot.words, width); first = 0; }
            if (cflag) { if (!first) och(' '); ofmt(tot.bytes, width); first = 0; }
            if (mflag) { if (!first) och(' '); ofmt(tot.chars, width); first = 0; }
            och(' ');
            {
                const char *p = "total";
                while (*p)
                    och((unsigned char)*p++);
            }
            och('\n');
        }
    }
    oflush();
    return rc;
}

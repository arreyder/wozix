/* tac -- concatenate and print files in reverse line order
 *   tac [file...]
 * Reads each file (or stdin if none / "-") into memory and prints lines
 * from last to first, matching GNU tac semantics (including files whose
 * final line lacks a trailing newline). Handles maux/ProDOS high-bit text. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A2-1763: static 2 KiB read chunk and 1 KiB output batch.  The old path
 * used a 512-byte stack chunk (four times the read() calls) and one
 * fwrite() per line; reversed lines now accumulate in obuf and leave in
 * one write() per batch.  Both buffers are static so neither costs soft
 * stack. */
static char tbuf[2048];
static char obuf[1024];
static size_t olen;
static int oerr;

static void oflush(void)
{
    if (olen) {
        if (write(1, obuf, olen) != (ssize_t)olen)
            oerr = 1;
        olen = 0;
    }
}

static int tac_fd(int fd, const char *name)
{
    char *buf = NULL;
    size_t cap = 0, len = 0;
    int n;
    size_t end;

    olen = 0;
    oerr = 0;
    for (;;) {
        n = read(fd, tbuf, sizeof tbuf);
        if (n < 0) {
            fprintf(stderr, "tac: %s: %s\n", name, strerror(errno));
            free(buf);
            return 1;
        }
        if (n == 0)
            break;
        if (len + (size_t)n > cap) {
            size_t ncap = cap ? cap * 2 : 4096;
            char *nb;
            while (ncap < len + (size_t)n)
                ncap *= 2;
            nb = realloc(buf, ncap);
            if (!nb) {
                fprintf(stderr, "tac: out of memory\n");
                free(buf);
                return 1;
            }
            buf = nb;
            cap = ncap;
        }
        /* A2-1763: store raw bytes; normalization (strip high bit,
         * CR becomes LF) is folded into the backward emit pass below,
         * removing one full pass over the data. */
        memcpy(buf + len, tbuf, (size_t)n);
        len += (size_t)n;
    }

    if (len == 0) {
        free(buf);
        return 0;
    }

    /* Emit lines from the end backwards, batched through obuf.  A line
     * separator is any byte whose normalized form is '\n' (raw LF, raw
     * CR, or either with the high bit set); q walks to the separator
     * that starts the last line and the segment is normalized into
     * obuf on the way out. */
    end = len;
    while (end > 0) {
        char *base = buf;
        char *q = buf + end - 1;
        size_t start;
        {
            char qc = (char)(*q & 0x7F);
            if (qc == '\n' || qc == '\r') {
                if (q == base) {
                    start = 0;
                } else {
                    --q;
                    while (q > base) {
                        char c = (char)(*q & 0x7F);
                        if (c == '\n' || c == '\r')
                            break;
                        --q;
                    }
                    qc = (char)(*q & 0x7F);
                    start = (qc == '\n' || qc == '\r')
                        ? (size_t)(q - base) + 1 : 0;
                }
            } else {
                while (q > base) {
                    char c = (char)(*q & 0x7F);
                    if (c == '\n' || c == '\r')
                        break;
                    --q;
                }
                qc = (char)(*q & 0x7F);
                start = (qc == '\n' || qc == '\r')
                    ? (size_t)(q - base) + 1 : 0;
            }
        }
        {
            char *p = buf + start, *stop = buf + end;
            while (p < stop) {
                char c = (char)(*p++ & 0x7F);
                char oc = (c == '\r') ? '\n' : c;
                if (olen == sizeof obuf)
                    oflush();
                obuf[olen++] = oc;
            }
        }
        end = start;
    }

    oflush();
    free(buf);
    if (oerr) {
        fprintf(stderr, "tac: write error\n");
        return 1;
    }
    return 0;
}

int main(int argc, char *argv[])
{
    int i, ret = 0, fd;

    if (argc <= 1)
        return tac_fd(0, "-");

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-") == 0) {
            ret |= tac_fd(0, "-");
        } else {
            fd = open(argv[i], O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "tac: %s: %s\n", argv[i], strerror(errno));
                ret = 1;
                continue;
            }
            ret |= tac_fd(fd, argv[i]);
            close(fd);
        }
    }
    return ret;
}

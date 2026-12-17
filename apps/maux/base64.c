/* base64 -- RFC 4648 base64 encode/decode
 *   base64 [-d] [-i] [-w COLS] [FILE]
 * Uses maux_set_binary() on stdin (encode) / stdout (decode) so binary data
 * passes cleanly through pipes and redirections without Apple II text mapping. */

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

static const char b64tab[65] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int col = 0;
static int wrap = 76;

static void emit_ch(int c)
{
    putchar(c);
    if (wrap > 0 && ++col >= wrap) {
        putchar('\n');
        col = 0;
    }
}

static int do_encode(int fd)
{
    unsigned char in[255];
    unsigned char rem[3];
    int rlen = 0;
    int n, i;

    for (;;) {
        n = read(fd, in, sizeof in);
        if (n < 0) {
            fprintf(stderr, "base64: read error: %s\n", strerror(errno));
            return 1;
        }
        if (n == 0)
            break;
        i = 0;
        if (rlen > 0) {
            while (rlen < 3 && i < n)
                rem[rlen++] = in[i++];
            if (rlen == 3) {
                unsigned long v = ((unsigned long)rem[0] << 16) |
                                  ((unsigned long)rem[1] << 8) | rem[2];
                emit_ch(b64tab[(v >> 18) & 63]);
                emit_ch(b64tab[(v >> 12) & 63]);
                emit_ch(b64tab[(v >> 6) & 63]);
                emit_ch(b64tab[v & 63]);
                rlen = 0;
            }
        }
        while (i + 3 <= n) {
            unsigned long v = ((unsigned long)in[i] << 16) |
                              ((unsigned long)in[i + 1] << 8) | in[i + 2];
            emit_ch(b64tab[(v >> 18) & 63]);
            emit_ch(b64tab[(v >> 12) & 63]);
            emit_ch(b64tab[(v >> 6) & 63]);
            emit_ch(b64tab[v & 63]);
            i += 3;
        }
        while (i < n)
            rem[rlen++] = in[i++];
    }

    if (rlen == 1) {
        unsigned long v = (unsigned long)rem[0] << 16;
        emit_ch(b64tab[(v >> 18) & 63]);
        emit_ch(b64tab[(v >> 12) & 63]);
        emit_ch('=');
        emit_ch('=');
    } else if (rlen == 2) {
        unsigned long v = ((unsigned long)rem[0] << 16) |
                          ((unsigned long)rem[1] << 8);
        emit_ch(b64tab[(v >> 18) & 63]);
        emit_ch(b64tab[(v >> 12) & 63]);
        emit_ch(b64tab[(v >> 6) & 63]);
        emit_ch('=');
    }
    if (col > 0 && wrap > 0)
        putchar('\n');
    return ferror(stdout) ? 1 : 0;
}

static signed char b64val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return (signed char)(c - 'A');
    if (c >= 'a' && c <= 'z') return (signed char)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (signed char)(c - '0' + 52);
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int do_decode(int fd, int ignore_garbage)
{
    unsigned char in[256], out[256];
    unsigned char q[4];
    int qn = 0, pad = 0, outn = 0;
    int n, i;

    for (;;) {
        n = read(fd, in, sizeof in);
        if (n < 0) {
            fprintf(stderr, "base64: read error: %s\n", strerror(errno));
            return 1;
        }
        if (n == 0)
            break;
        for (i = 0; i < n; ++i) {
            unsigned char c = in[i] & 0x7F;
            signed char v;
            if (c == '\n' || c == '\r' || c == ' ' || c == '\t')
                continue;
            if (c == '=') {
                if (qn < 2) {
                    fprintf(stderr, "base64: invalid input\n");
                    return 1;
                }
                q[qn++] = 0;
                ++pad;
            } else {
                v = b64val(c);
                if (v < 0) {
                    if (ignore_garbage)
                        continue;
                    fprintf(stderr, "base64: invalid input\n");
                    return 1;
                }
                if (pad > 0) {
                    fprintf(stderr, "base64: invalid input\n");
                    return 1;
                }
                q[qn++] = (unsigned char)v;
            }
            if (qn == 4) {
                unsigned long bits = ((unsigned long)q[0] << 18) |
                                     ((unsigned long)q[1] << 12) |
                                     ((unsigned long)q[2] << 6) | q[3];
                out[outn++] = (unsigned char)((bits >> 16) & 0xFF);
                if (pad < 2)
                    out[outn++] = (unsigned char)((bits >> 8) & 0xFF);
                if (pad < 1)
                    out[outn++] = (unsigned char)(bits & 0xFF);
                if (outn >= 252) {
                    if (write(1, out, (unsigned)outn) != outn)
                        return 1;
                    outn = 0;
                }
                qn = 0;
                pad = 0;
            }
        }
    }
    if (outn > 0) {
        if (write(1, out, (unsigned)outn) != outn)
            return 1;
    }
    if (qn != 0) {
        fprintf(stderr, "base64: invalid input\n");
        return 1;
    }
    return 0;
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: base64 [-d] [-i] [-w cols] [file]\n");
        return 0;
    }
    int c, decode = 0, ignore = 0, fd = 0, ret;
    const char *path = NULL;

    while ((c = getopt(argc, argv, "diw:")) != -1) {
        switch (c) {
        case 'd': decode = 1; break;
        case 'i': ignore = 1; break;
        case 'w':
            wrap = atoi(optarg);
            if (wrap < 0) {
                fprintf(stderr, "base64: invalid wrap size\n");
                return 1;
            }
            break;
        default:
            fprintf(stderr, "usage: base64 [-d] [-i] [-w cols] [file]\n");
            return 1;
        }
    }
    if (optind < argc && strcmp(argv[optind], "-") != 0) {
        path = argv[optind];
        fd = open(path, O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "base64: %s: %s\n", path, strerror(errno));
            return 1;
        }
    }

    if (decode) {
        maux_set_binary(1, 1);
        ret = do_decode(fd, ignore);
    } else {
        if (fd == 0)
            maux_set_binary(0, 1);
        ret = do_encode(fd);
    }
    if (path)
        close(fd);
    return ret;
}

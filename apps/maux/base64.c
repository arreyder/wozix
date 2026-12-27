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

/* A2-1766: batched encode output + 8-bit group decomposition.  The old
 * path emitted four putchar() calls per group with 32-bit shifts
 * ((v >> 18) etc. on unsigned long).  Chars now land in a 512-byte
 * static buffer flushed by write(); each group is decomposed with
 * byte-sized shifts/masks only.  A2-1696 measured buffering alone at
 * −2.2% (rejected); the win here is removing both the per-char stdio
 * call and the 32-bit shift skeleton from the hot loop.
 * A2-3939 (P0-FS-THROUGHPUT-OPT slice 8): encode output buffer
 * 512 -> 2048 B so one write() covers four kernel blocks. */
static unsigned char ebuf[2048];
static unsigned elen;
static int eerr;

static void eflush(void)
{
    if (elen) {
        if (write(1, ebuf, elen) != (int)elen)
            eerr = 1;
        elen = 0;
    }
}

/* room for one 4-char group plus wrap newlines (worst case wrap==1:
 * one newline per char, hence 4 + 4) */
static void egroup_room(void)
{
    if (elen > sizeof ebuf - 9)
        eflush();
}

static void emit_ch(int c)
{
    ebuf[elen++] = (unsigned char)c;
    if (wrap > 0 && ++col >= wrap) {
        ebuf[elen++] = '\n';
        col = 0;
    }
}

static void emit3(unsigned a, unsigned b, unsigned c)
{
    egroup_room();
    emit_ch(b64tab[a >> 2]);
    emit_ch(b64tab[((a & 3u) << 4) | (b >> 4)]);
    emit_ch(b64tab[((b & 15u) << 2) | (c >> 6)]);
    emit_ch(b64tab[c & 63u]);
}

static int do_encode(int fd)
{
    /* A2-3939: 2048 B read chunks; kernel serves <=512 B XFER blocks
     * internally, so one read() amortizes over four blocks. */
    static unsigned char in[2048];
    unsigned char rem[3];
    int rlen = 0;
    int n, i;

    elen = 0;
    eerr = 0;
    /* A2-1787: group-counted wrap fast path when wrap is a multiple of
     * 4 and col starts group-aligned: one counter test per group
     * instead of four per-char wrap checks in the loop below. */
    int gleft = (wrap > 0 && (wrap & 3) == 0 && (col & 3) == 0 && col < wrap)
              ? (wrap - col) / 4 : 0;
    /* NB: col intentionally not reset — it is process-global state that
     * starts at 0 (single-shot processes always see the same stream). */
    for (;;) {
        n = read(fd, in, sizeof in);
        if (n < 0) {
            fprintf(stderr, "base64: read error: %s\n", strerror(errno));
            eflush();
            return 1;
        }
        if (n == 0)
            break;
        i = 0;
        if (rlen > 0) {
            while (rlen < 3 && i < n)
                rem[rlen++] = in[i++];
            if (rlen == 3) {
                emit3(rem[0], rem[1], rem[2]);
                rlen = 0;
                /* emit3 advanced col via emit_ch without touching
                 * gleft: resync the group counter from col. */
                if (gleft && (col & 3) == 0 && col < wrap)
                    gleft = (wrap - col) / 4;
            }
        }
        while (i + 3 <= n) {
            /* A2-1766: group emitted inline (no per-group call layer);
             * col is cached across the group and stored back once. */
            unsigned a = in[i], b = in[i + 1], c = in[i + 2];
            if (elen > sizeof ebuf - 9)
                eflush();
            if (gleft) {
                ebuf[elen++] = (unsigned char)b64tab[a >> 2];
                ebuf[elen++] = (unsigned char)b64tab[((a & 3u) << 4) | (b >> 4)];
                ebuf[elen++] = (unsigned char)b64tab[((b & 15u) << 2) | (c >> 6)];
                ebuf[elen++] = (unsigned char)b64tab[c & 63u];
                col += 4;
                if (--gleft == 0) {
                    ebuf[elen++] = '\n';
                    col = 0;
                    gleft = wrap >> 2;
                }
            } else {
                int cc = col;
                ebuf[elen++] = (unsigned char)b64tab[a >> 2];
                if (wrap > 0 && ++cc >= wrap) { ebuf[elen++] = '\n'; cc = 0; }
                ebuf[elen++] = (unsigned char)b64tab[((a & 3u) << 4) | (b >> 4)];
                if (wrap > 0 && ++cc >= wrap) { ebuf[elen++] = '\n'; cc = 0; }
                ebuf[elen++] = (unsigned char)b64tab[((b & 15u) << 2) | (c >> 6)];
                if (wrap > 0 && ++cc >= wrap) { ebuf[elen++] = '\n'; cc = 0; }
                ebuf[elen++] = (unsigned char)b64tab[c & 63u];
                if (wrap > 0 && ++cc >= wrap) { ebuf[elen++] = '\n'; cc = 0; }
                col = cc;
            }
            i += 3;
        }
        while (i < n)
            rem[rlen++] = in[i++];
    }

    if (rlen == 1) {
        unsigned a = rem[0];
        egroup_room();
        emit_ch(b64tab[a >> 2]);
        emit_ch(b64tab[(a & 3u) << 4]);
        emit_ch('=');
        emit_ch('=');
    } else if (rlen == 2) {
        unsigned a = rem[0], b = rem[1];
        egroup_room();
        emit_ch(b64tab[a >> 2]);
        emit_ch(b64tab[((a & 3u) << 4) | (b >> 4)]);
        emit_ch(b64tab[(b & 15u) << 2]);
        emit_ch('=');
    }
    if (col > 0 && wrap > 0)
        ebuf[elen++] = '\n';
    eflush();
    return eerr ? 1 : 0;
}

/* A2-1766: lazily built 128-entry decode table replaces the five-way
 * range branch chain in b64val; built once per process. */
static signed char b64dec[128];
static int b64dec_init;

static void b64dec_build(void)
{
    int i;
    if (b64dec_init)
        return;
    b64dec_init = 1;
    for (i = 0; i < 128; ++i)
        b64dec[i] = -1;
    for (i = 0; i < 26; ++i) {
        b64dec['A' + i] = (signed char)i;
        b64dec['a' + i] = (signed char)(i + 26);
    }
    for (i = 0; i < 10; ++i)
        b64dec['0' + i] = (signed char)(i + 52);
    b64dec['+'] = 62;
    b64dec['/'] = 63;
}


static int do_decode(int fd, int ignore_garbage)
{
    /* A2-3939: 2048 B reads.  Output stays 256 B with the 252 B flush:
     * the flushed-batch size is observable on invalid-input errors
     * (already-flushed prefix remains, buffered tail is dropped), so
     * enlarging it would change error-path output. */
    static unsigned char in[2048], out[256];
    b64dec_build();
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
            /* A2-1787: clean-input quantum fast path -- four alphabet
             * chars with no whitespace/pad handling per char.  Any
             * other shape falls through to the per-char path below. */
            if (qn == 0 && i + 3 < n) {
                signed char v0 = b64dec[in[i] & 0x7F];
                if (v0 >= 0) {
                    signed char v1 = b64dec[in[i + 1] & 0x7F];
                    signed char v2 = b64dec[in[i + 2] & 0x7F];
                    signed char v3 = b64dec[in[i + 3] & 0x7F];
                    if (v1 >= 0 && v2 >= 0 && v3 >= 0) {
                        out[outn++] = (unsigned char)((v0 << 2) | (v1 >> 4));
                        out[outn++] = (unsigned char)(((v1 & 15) << 4) | (v2 >> 2));
                        out[outn++] = (unsigned char)(((v2 & 3) << 6) | v3);
                        i += 3;
                        if (outn >= 252) {
                            if (write(1, out, (unsigned)outn) != outn)
                                return 1;
                            outn = 0;
                        }
                        continue;
                    }
                }
            }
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
                v = b64dec[c];   /* c already masked to 7 bits above */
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
                /* byte decomposition, no 32-bit shifts (A2-1766) */
                out[outn++] = (unsigned char)((q[0] << 2) | (q[1] >> 4));
                if (pad < 2)
                    out[outn++] = (unsigned char)(((q[1] & 15) << 4) | (q[2] >> 2));
                if (pad < 1)
                    out[outn++] = (unsigned char)(((q[2] & 3) << 6) | q[3]);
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

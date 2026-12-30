/* unzx02 -- unpack a .zx02 file (A2-1070).
 *
 *   unzx02 [-o out] in.zx02 [out]
 *
 * Decodes the whole-file ZX02 stream that internal/zx02.Compress and the lab
 * tooling produce (window <= 4096 bytes; see unzx02_core.h). Without an
 * output name the input's .zx02 suffix is stripped (".out" is appended when
 * there is none); "-" is standard input or output, switched to binary so the
 * bytes pass unchanged. The output is written through a 512-byte buffer and
 * removed when the stream is malformed, so a failed unpack leaves no
 * half-written file. Exit: 0 ok, 1 cannot open/decode/write, 2 usage.
 */

#include "cli_help.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

#include "unzx02_core.h"

struct in {
    int fd;
    unsigned char buf[512];
    unsigned n, i;
};

struct out {
    int fd;
    unsigned char buf[512];
    unsigned n;
};

static struct in g_in;
static struct out g_out;

static int in_get(void *ctx)
{
    struct in *io = &g_in;

    (void)ctx;

    if (io->i >= io->n) {
        int got = (int)read(io->fd, io->buf, sizeof io->buf);

        if (got <= 0)
            return -1;
        io->n = (unsigned)got;
        io->i = 0;
    }
    return io->buf[io->i++];
}

static int out_flush(struct out *io)
{
    unsigned n = 0;

    while (n < io->n) {
        int w = (int)write(io->fd, io->buf + n, io->n - n);

        if (w <= 0)
            return -1;
        n += (unsigned)w;
    }
    io->n = 0;
    return 0;
}

static int out_put(void *ctx, unsigned char c)
{
    struct out *io = &g_out;

    (void)ctx;

    io->buf[io->n++] = c;
    if (io->n == sizeof io->buf)
        return out_flush(io);
    return 0;
}

static void usage(void)
{
    tf_puts(2, "usage: unzx02 [-o out] in.zx02 [out]\n");
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    static char outname[96];
    const char *inpath = 0, *outpath = 0;
    static struct uz z;               /* the 4 KiB window lives in .bss */
    long n;
    int i, r, made = 0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) {
            outpath = argv[++i];
        } else if (argv[i][0] == '-' && argv[i][1] && strcmp(argv[i], "-")) {
            usage();
            return 2;
        } else if (!inpath) {
            inpath = argv[i];
        } else if (!outpath) {
            outpath = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    if (!inpath) {
        usage();
        return 2;
    }
    if (!outpath) {
        unsigned len = (unsigned)strlen(inpath);

        if (len > 5 && !strcmp(inpath + len - 5, ".zx02")) {
            if (len - 5 >= sizeof outname) {
                tf_puts(2, "unzx02: output name too long\n");
                return 1;
            }
            memcpy(outname, inpath, len - 5);
            outname[len - 5] = 0;
        } else {
            if (len + 5 >= sizeof outname) {
                tf_puts(2, "unzx02: output name too long\n");
                return 1;
            }
            strcpy(outname, inpath);
            strcat(outname, ".out");
        }
        outpath = outname;
    }
    g_in.n = g_in.i = 0;
    g_out.n = 0;
    if (!strcmp(inpath, "-")) {
        g_in.fd = 0;
        maux_set_binary(0, 1);
    } else {
        g_in.fd = open(inpath, O_RDONLY);
        if (g_in.fd < 0) {
            tf_puts(2, "unzx02: cannot open ");
            tf_puts(2, inpath);
            tf_nl(2);
            return 1;
        }
    }
    if (!strcmp(outpath, "-")) {
        g_out.fd = 1;
        maux_set_binary(1, 1);
    } else {
        g_out.fd = open(outpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (g_out.fd < 0) {
            tf_puts(2, "unzx02: cannot create ");
            tf_puts(2, outpath);
            tf_nl(2);
            return 1;
        }
        made = 1;
    }
    z.get = in_get;
    z.put = out_put;
    z.ctx = 0;                          /* the callbacks use the one stream */
    n = uz_decode(&z);
    r = n < 0 || out_flush(&g_out) < 0 ? -1 : 0;
    if (g_in.fd > 2)
        close(g_in.fd);
    if (g_out.fd > 2)
        close(g_out.fd);
    if (r) {
        if (made)
            unlink(outpath);
        tf_puts(2, "unzx02: malformed, truncated or over-long stream\n");
        return 1;
    }
    return 0;
}

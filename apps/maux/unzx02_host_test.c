/* unzx02_host_test.c -- unzx02_core.h on the host (A2-1070):
 * unzx02_host_test FILE.zx02 EXPECTED [--truncate-only]. The decoder is
 * driven through memory callbacks, exactly the core the tool runs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unzx02_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

struct mem {
    const unsigned char *in;
    unsigned long len, pos;
    unsigned char *out;
    unsigned long outlen;
};

static int mget(void *ctx)
{
    struct mem *m = (struct mem *)ctx;

    return m->pos < m->len ? m->in[m->pos++] : -1;
}

static int mput(void *ctx, unsigned char c)
{
    struct mem *m = (struct mem *)ctx;

    if (m->outlen >= UZ_MAX_OUT)
        return -1;
    m->out[m->outlen++] = c;
    return 0;
}

static unsigned char *slurp(const char *path, unsigned long *len)
{
    FILE *f = fopen(path, "rb");
    unsigned char *b;
    long n;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) {
        fclose(f);
        return 0;
    }
    b = malloc((size_t)n + 1);
    if (!b) {
        fclose(f);
        return 0;
    }
    *len = (unsigned long)fread(b, 1, (size_t)n, f);
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    unsigned char *in, *exp, *out;
    unsigned long inlen = 0, explen = 0;
    struct mem m;
    struct uz z;
    long n;

    if (argc != 3)
        return 2;
    in = slurp(argv[1], &inlen);
    exp = slurp(argv[2], &explen);
    if (!in || !exp)
        return 2;
    out = malloc(UZ_MAX_OUT + 1);
    if (!out)
        return 2;

    memset(&m, 0, sizeof m);
    m.in = in;
    m.len = inlen;
    m.out = out;
    memset(&z, 0, sizeof z);
    z.get = mget;
    z.put = mput;
    z.ctx = &m;
    n = uz_decode(&z);
    CHECK(n >= 0 && (unsigned long)n == explen && !memcmp(out, exp, explen),
          "%s: decoded %ld bytes, want %lu", argv[1], n, explen);

    if (inlen > 1) {                    /* a chopped stream must be refused */
        m.pos = 0;
        m.outlen = 0;
        m.len = inlen - 1;
        CHECK(uz_decode(&z) < 0, "%s: the truncated stream is refused", argv[1]);
    }
    m.pos = 0;
    m.outlen = 0;
    m.len = 1;
    m.in = (const unsigned char *)"\0";
    CHECK(uz_decode(&z) < 0, "a one-byte stream is refused");
    m.len = 0;
    CHECK(uz_decode(&z) < 0, "an empty stream is refused");

    free(out);
    free(in);
    free(exp);
    printf("unzx02_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

/* cksum -- POSIX CRC checksum and byte count (A2-1653).
 *
 * Native replacement for the release cksum.s, wired through
 * sdk/maux wpu_svc (WPU CRC32-POSIX engine when present, identical
 * 65C02 software otherwise; WOZIX_NO_OFFLOAD=1 forces software).
 * Behavior matches cksum.s: prints "CRC OCTETS NAME" per operand,
 * no NAME column for the implicit stdin read, an unopenable file
 * prints "cksum: cannot open NAME" to stderr and is skipped, exit
 * status 1 if any operand failed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wpu_svc.h>

static void print_u32(unsigned long v)
{
    printf("%lu", v);
}

static void print_len(const wpu_cksum_ctx *ctx)
{
    if (ctx->len_hi) {
        printf("%lu%010lu", (unsigned long)ctx->len_hi,
               (unsigned long)ctx->len_lo);
    } else {
        printf("%lu", (unsigned long)ctx->len_lo);
    }
}

static int sum_stream(FILE *f, const char *name, int named)
{
    unsigned char buf[512];
    size_t n;
    wpu_cksum_ctx ctx;
    wpu_cksum_init(&ctx);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        wpu_cksum_update(&ctx, buf, n);
    if (ferror(f)) {
        fprintf(stderr, "cksum: read error: %s\n", named ? name : "-");
        return 1;
    }
    print_u32((unsigned long)wpu_cksum_finish(&ctx));
    putchar(' ');
    print_len(&ctx);
    if (named)
        printf(" %s", name);
    putchar('\n');
    return 0;
}

int main(int argc, char **argv)
{
    int i, rc = 0;
    if (argc < 2)
        return sum_stream(stdin, NULL, 0);
    for (i = 1; i < argc; ++i) {
        FILE *f;
        if (!strcmp(argv[i], "-")) {
            if (sum_stream(stdin, "-", 1))
                rc = 1;
            continue;
        }
        f = fopen(argv[i], "rb");
        if (!f) {
            fprintf(stderr, "cksum: cannot open %s\n", argv[i]);
            rc = 1;
            continue;
        }
        if (sum_stream(f, argv[i], 1))
            rc = 1;
        fclose(f);
    }
    return rc;
}

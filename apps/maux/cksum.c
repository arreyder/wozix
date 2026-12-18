/* cksum -- POSIX CRC checksum and byte count (A2-1653).
 *
 * Native replacement for the release cksum.s, wired through
 * sdk/maux wpu_svc (WPU CRC32-POSIX engine when present, identical
 * 65C02 software otherwise; WOZIX_NO_OFFLOAD=1 forces software).
 * Behavior matches cksum.s: prints "CRC OCTETS NAME" per operand,
 * no NAME column for the implicit stdin read, an unopenable file
 * prints "cksum: cannot open NAME" to stderr and is skipped, exit
 * status 1 if any operand failed. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

/* A2-1658: fd + read(), not FILE + fread.  The guest build linked
 * ministdio's weak fread/ferror against the strong stdio-full fopen FILE,
 * and every read reported "cksum: read error" (the A2-1653 build was
 * HOST-only).  Plain read() also keeps the heap out of it. */
static int sum_fd(int fd, const char *name, int named)
{
    unsigned char buf[512];
    int n;
    wpu_cksum_ctx ctx;
    wpu_cksum_init(&ctx);
    while ((n = read(fd, buf, sizeof buf)) > 0)
        wpu_cksum_update(&ctx, buf, (size_t)n);
    if (n < 0) {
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
        return sum_fd(0, NULL, 0);
    for (i = 1; i < argc; ++i) {
        int fd;
        if (!strcmp(argv[i], "-")) {
            if (sum_fd(0, "-", 1))
                rc = 1;
            continue;
        }
        fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "cksum: cannot open %s\n", argv[i]);
            rc = 1;
            continue;
        }
        if (sum_fd(fd, argv[i], 1))
            rc = 1;
        close(fd);
    }
    return rc;
}

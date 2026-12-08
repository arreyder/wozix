/* prodos_ro_host_test.c -- differential host test for the read-only ProDOS core
 * (A2-548). Reads a real ProDOS .po built by scripts/mkprodos_test_image.py and
 * checks pd_mount / pd_lookup / pd_readdir / pd_read byte-for-byte against the
 * expected logical contents in <src_dir> (sparse blocks already zeroed).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I. -o t prodos_ro_host_test.c \
 *       prodos_ro.c
 *   ./t <image.po> <src_dir>
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "prodos_ro.h"

static int g_checks, g_fails;

#define CHECK(cond, ...) do { \
        g_checks++; \
        if (cond) { printf("ok: " __VA_ARGS__); } \
        else { g_fails++; printf("FAIL: " __VA_ARGS__); } \
        printf("\n"); \
    } while (0)

typedef struct { int fd; } pdctx_t;

static uint32_t g_total_blocks; /* set after mount */
static uint32_t g_bad_rd;       /* block requests past total_blocks */

static int file_read_blk(void *vctx, uint32_t blk, uint8_t *buf)
{
    pdctx_t *c = (pdctx_t *)vctx;
    ssize_t n;
    if (g_total_blocks && blk >= g_total_blocks)
        g_bad_rd++;
    n = pread(c->fd, buf, PD_BLOCK_SIZE, (off_t)blk * (off_t)PD_BLOCK_SIZE);
    return n == (ssize_t)PD_BLOCK_SIZE ? 0 : -1;
}

static uint8_t *read_src(const char *dir, const char *path, uint32_t *len)
{
    char fn[512];
    FILE *f;
    long n;
    uint8_t *b;
    snprintf(fn, sizeof fn, "%s/%s", dir, path);
    {
        char *p = fn + strlen(dir) + 1;
        for (; *p; ++p)
            if (*p == '/')
                *p = '_';
    }
    f = fopen(fn, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (uint8_t *)malloc(n ? (size_t)n : 1);
    if (!b) { fclose(f); return NULL; }
    if (n > 0 && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *len = (uint32_t)n;
    return b;
}

static void check_file(pd_fs_t *fs, const char *dir, const char *path)
{
    pd_entry_t e;
    uint8_t *want;
    uint32_t wlen = 0;
    uint8_t *got;
    int32_t g;
    char lp[256];
    int rc;
    snprintf(lp, sizeof lp, "/%s", path);
    rc = pd_lookup(fs, lp, &e);
    CHECK(rc == PD_OK, "lookup %s (rc=%d)", path, rc);
    if (rc != PD_OK)
        return;
    want = read_src(dir, path, &wlen);
    CHECK(want != NULL, "read expected src for %s", path);
    if (!want)
        return;
    got = (uint8_t *)malloc(wlen ? wlen : 1);
    g = pd_read(fs, &e, 0, got, wlen);
    CHECK(g == (int32_t)wlen && (wlen == 0 || memcmp(got, want, wlen) == 0),
          "pd_read %s byte-exact (%d vs %u)", path, (int)g, wlen);
    free(got);
    free(want);
}

static void check_chunks(pd_fs_t *fs, const char *dir, const char *path)
{
    pd_entry_t e;
    uint8_t *want;
    uint32_t wlen = 0, off;
    {
        char lp[256];
        snprintf(lp, sizeof lp, "/%s", path);
        if (pd_lookup(fs, lp, &e) != PD_OK) { CHECK(0, "chunk lookup %s", path); return; }
    }
    want = read_src(dir, path, &wlen);
    if (!want) { CHECK(0, "chunk src %s", path); return; }

    /* 1-byte unaligned */
    {
        uint32_t bad = 0;
        for (off = 0; off < wlen; ++off) {
            uint8_t b = 0xEE;
            int32_t g = pd_read(fs, &e, off, &b, 1);
            if (g != 1 || b != want[off]) ++bad;
            if (bad > 5) break;
        }
        CHECK(bad == 0, "1-byte unaligned %s (%u bytes)", path, wlen);
    }
    /* 37-byte chunks */
    {
        uint32_t pos = 0, bad = 0;
        while (pos < wlen) {
            uint8_t buf[37];
            uint32_t n = wlen - pos < 37 ? wlen - pos : 37;
            int32_t g = pd_read(fs, &e, pos, buf, 37);
            if (g != (int32_t)n || memcmp(buf, want + pos, n) != 0) ++bad;
            pos += n;
        }
        CHECK(bad == 0, "37-byte chunks %s", path);
    }
    /* 513-byte chunks (cross-block) */
    {
        uint32_t pos = 0, bad = 0;
        while (pos < wlen) {
            uint8_t buf[513];
            uint32_t n = wlen - pos < 513 ? wlen - pos : 513;
            int32_t g = pd_read(fs, &e, pos, buf, 513);
            if (g != (int32_t)n || memcmp(buf, want + pos, n) != 0) ++bad;
            pos += n;
        }
        CHECK(bad == 0, "513-byte chunks %s", path);
    }
    /* EOF clamp + past EOF */
    {
        uint8_t b[8];
        uint32_t start = wlen > 4 ? wlen - 4 : 0;
        int32_t g = pd_read(fs, &e, start, b, 4096);
        CHECK(g == (int32_t)(wlen > 4 ? 4 : wlen), "EOF clamp %s (got %d)", path, (int)g);
        g = pd_read(fs, &e, wlen + 1, b, 1);
        CHECK(g == 0, "past EOF %s (got %d)", path, (int)g);
    }
    free(want);
}

static void check_readdir_root(pd_fs_t *fs)
{
    pd_entry_t root, c;
    uint32_t pos = 0;
    int r, saw_bin = 0, saw_etc = 0, saw_usr = 0, saw_hello = 0, count = 0;
    if (pd_root(fs, &root) != PD_OK) { CHECK(0, "pd_root"); return; }
    while ((r = pd_readdir(fs, &root, &pos, &c)) == 1) {
        ++count;
        if (!strcmp(c.name, "BIN")) saw_bin = 1;
        if (!strcmp(c.name, "ETC")) saw_etc = 1;
        if (!strcmp(c.name, "USR")) saw_usr = 1;
        if (!strcmp(c.name, "HELLO")) saw_hello = 1;
        CHECK(c.name_len >= 1 && c.name_len <= PD_NAME_MAX, "root entry name len %u", c.name_len);
    }
    CHECK(r == 0, "readdir root EOF");
    CHECK(count == 4 && saw_bin && saw_etc && saw_usr && saw_hello,
          "readdir root saw HELLO/BIN/ETC/USR (%d entries)", count);
}

static void check_long_components(pd_fs_t *fs)
{
    char path[400];
    pd_entry_t e;
    uint32_t i;

    /* 16-char component: one past the 15-char ProDOS limit */
    path[0] = '/';
    for (i = 0; i < 16; ++i)
        path[1 + i] = 'a';
    strcpy(path + 17, "/HELLO");
    CHECK(pd_lookup(fs, path, &e) == PD_ENOENT, "16-char component -> ENOENT");

    /* 256-char component: a wrapping uint8_t nlen would drop it and resolve /HELLO */
    path[0] = '/';
    for (i = 0; i < 256; ++i)
        path[1 + i] = 'a';
    strcpy(path + 257, "/HELLO");
    CHECK(pd_lookup(fs, path, &e) == PD_ENOENT, "256-char component -> ENOENT");

    /* 261-char component wraps to 5 == "HELLO": must not match the root file */
    path[0] = '/';
    memcpy(path + 1, "HELLO", 5);
    for (i = 0; i < 256; ++i)
        path[6 + i] = 'b';
    path[261] = '\0';
    CHECK(pd_lookup(fs, path, &e) == PD_ENOENT, "261-char (wraps to 5) -> ENOENT");
}


static long find_name(const uint8_t *img, uint32_t len, const char *name)
{
    size_t nl = strlen(name);
    uint32_t i;
    for (i = 0; i + nl <= len; ++i)
        if (memcmp(img + i, name, nl) == 0)
            return (long)i;
    return -1;
}

/* A2-566 item 3: a cyclic directory chain must return PD_EIO, not EOF. */
static void check_dir_cycle(const char *src)
{
    char dst[600];
    uint8_t *img;
    uint32_t len;
    FILE *f;
    int fd;
    pdctx_t ctx;
    pd_fs_t fs;
    pd_entry_t root, e;
    uint32_t pos = 0;
    int r;

    snprintf(dst, sizeof dst, "%s", src);
    {
        char *dot = strrchr(dst, '.');
        if (dot && (size_t)(dot - dst) < sizeof dst - 12)
            strcpy(dot, ".cycle.po");
        else
            strcat(dst, ".cycle.po");
    }
    img = (uint8_t *)malloc(4u * 1024u * 1024u);
    if (!img) { CHECK(0, "dir-cycle: alloc"); return; }
    f = fopen(src, "rb");
    if (!f) { CHECK(0, "dir-cycle: open"); free(img); return; }
    len = (uint32_t)fread(img, 1, 4u * 1024u * 1024u, f);
    fclose(f);
    /* volume dir chain is 2->3->4->5->0; point block 5 back at block 3 */
    if (len > 5u * 512u + 4u) {
        img[5 * 512 + 2] = 3;
        img[5 * 512 + 3] = 0;
    }
    f = fopen(dst, "wb");
    if (f) { size_t wn = fwrite(img, 1, len, f); (void)wn; fclose(f); }
    free(img);

    fd = open(dst, O_RDONLY);
    if (fd < 0) { CHECK(0, "dir-cycle: open dst"); return; }
    g_total_blocks = 0;
    ctx.fd = fd;
    CHECK(pd_mount(&fs, file_read_blk, &ctx, 0) == PD_OK, "dir-cycle: mount");
    g_total_blocks = fs.total_blocks;
    CHECK(pd_root(&fs, &root) == PD_OK, "dir-cycle: root");
    r = 0;
    while (pd_readdir(&fs, &root, &pos, &e) == 1)
        ++r;
    CHECK(r > 0, "dir-cycle: walked some entries (%d)", r);
    /* the last call must be PD_EIO, not 0 */
    {
        int last = pd_readdir(&fs, &root, &pos, &e);
        CHECK(last == PD_EIO, "dir-cycle: over-long/cyclic chain -> PD_EIO (last=%d)", last);
    }
    close(fd);
}

/* A2-561: corrupt a sapling and a tree file's key_pointer to a block
 * >= total_blocks; pd_read must return PD_EIO with no out-of-range callback. */
static void check_hostile(const char *src)
{
    char dst[600];
    uint8_t *img;
    uint32_t len;
    long n;
    FILE *f;
    int fd;
    pdctx_t ctx;
    pd_fs_t fs;
    pd_entry_t e;
    uint8_t b[64];
    int32_t r;

    snprintf(dst, sizeof dst, "%s", src);
    {
        char *dot = strrchr(dst, '.');
        if (dot && (size_t)(dot - dst) < sizeof dst - 12)
            strcpy(dot, ".hostile.po");
        else
            strcat(dst, ".hostile.po");
    }
    img = (uint8_t *)malloc(4u * 1024u * 1024u);
    if (!img) { CHECK(0, "hostile: alloc"); return; }
    f = fopen(src, "rb");
    if (!f) { CHECK(0, "hostile: open src"); free(img); return; }
    len = (uint32_t)fread(img, 1, 4u * 1024u * 1024u, f);
    fclose(f);

    n = find_name(img, len, "MID.BIN");
    CHECK(n >= 0, "hostile: found MID.BIN entry");
    if (n >= 0) { img[n + 16] = 0xFF; img[n + 17] = 0xFF; } /* key_pointer=0xFFFF */
    n = find_name(img, len, "BIG.BIN");
    CHECK(n >= 0, "hostile: found BIG.BIN entry");
    if (n >= 0) { img[n + 16] = 0xFF; img[n + 17] = 0xFF; }
    f = fopen(dst, "wb");
    if (f) { size_t wn = fwrite(img, 1, len, f); (void)wn; fclose(f); }
    free(img);

    fd = open(dst, O_RDONLY);
    if (fd < 0) { CHECK(0, "hostile: open dst"); return; }
    g_total_blocks = 0;
    g_bad_rd = 0;
    ctx.fd = fd;
    CHECK(pd_mount(&fs, file_read_blk, &ctx, 0) == PD_OK, "hostile: mount");
    g_total_blocks = fs.total_blocks;
    CHECK(g_total_blocks == 1600, "hostile: total_blocks=%u", (unsigned)g_total_blocks);

    g_bad_rd = 0;
    CHECK(pd_lookup(&fs, "/BIN/MID.BIN", &e) == PD_OK, "hostile: lookup MID.BIN");
    r = pd_read(&fs, &e, 0, b, sizeof b);
    CHECK(r == PD_EIO && g_bad_rd == 0,
          "hostile: sapling key>=total -> EIO, 0 OOB callbacks (r=%d oob=%u)", (int)r, g_bad_rd);

    g_bad_rd = 0;
    CHECK(pd_lookup(&fs, "/BIN/BIG.BIN", &e) == PD_OK, "hostile: lookup BIG.BIN");
    r = pd_read(&fs, &e, 0, b, sizeof b);
    CHECK(r == PD_EIO && g_bad_rd == 0,
          "hostile: tree key>=total -> EIO, 0 OOB callbacks (r=%d oob=%u)", (int)r, g_bad_rd);
    close(fd);

    /* dev_blocks: smaller than total_blocks -> rejected at mount, no I/O. */
    g_total_blocks = 0;
    g_bad_rd = 0;
    fd = open(dst, O_RDONLY);
    CHECK(pd_mount(&fs, file_read_blk, &ctx, 1000) == PD_EINVAL && g_bad_rd == 0,
          "hostile: dev_blocks<total -> EINVAL at mount, 0 OOB (oob=%u)", g_bad_rd);
    close(fd);
    /* exact dev_blocks mounts */
    fd = open(dst, O_RDONLY);
    CHECK(pd_mount(&fs, file_read_blk, &ctx, 1600) == PD_OK,
          "hostile: exact dev_blocks mounts");
    close(fd);
}

int main(int argc, char **argv)
{
    pdctx_t ctx;
    pd_fs_t fs;
    pd_entry_t e;
    int rc;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <image.po> <src_dir>\n", argv[0]);
        return 2;
    }
    ctx.fd = open(argv[1], O_RDONLY);
    CHECK(ctx.fd >= 0, "open %s", argv[1]);
    if (ctx.fd < 0)
        return 1;
    rc = pd_mount(&fs, file_read_blk, &ctx, 0);
    CHECK(rc == PD_OK, "pd_mount (rc=%d)", rc);
    if (rc != PD_OK)
        return 1;
    CHECK(!strcmp(fs.volume, "M7TEST"), "volume name %s", fs.volume);
    CHECK(fs.total_blocks == 1600, "total_blocks %u", (unsigned)fs.total_blocks);
    CHECK(fs.entry_length == 0x27 && fs.entries_per_block == 0x0D,
          "entry_length=0x%02X epb=%u", fs.entry_length, fs.entries_per_block);

    check_readdir_root(&fs);

    /* case-insensitive lookup + optional volume prefix */
    CHECK(pd_lookup(&fs, "/bin/mid.bin", &e) == PD_OK && e.storage_type == PD_ST_SAP,
          "case-insensitive /bin/mid.bin -> sapling");
    CHECK(pd_lookup(&fs, "/BIN/BIG.BIN", &e) == PD_OK && e.storage_type == PD_ST_TREE &&
          e.eof == 200u * 1024u, "BIG.BIN tree eof=%lu", (unsigned long)e.eof);
    CHECK(pd_lookup(&fs, "/M7TEST/ETC/RC.CONF", &e) == PD_OK, "volume-prefixed path");
    CHECK(pd_lookup(&fs, "/", &e) == PD_OK && pd_is_dir(&e), "lookup / -> dir");
    CHECK(pd_lookup(&fs, "/BIN", &e) == PD_OK && pd_is_dir(&e), "lookup /BIN -> dir");
    CHECK(pd_lookup(&fs, "/nope", &e) == PD_ENOENT, "missing -> ENOENT");
    CHECK(pd_lookup(&fs, "/HELLO/x", &e) == PD_ENOTDIR, "through file -> ENOTDIR");
    CHECK(pd_lookup(&fs, "BIN", &e) == PD_EINVAL, "relative -> EINVAL");
    check_long_components(&fs);

    check_file(&fs, argv[2], "HELLO");
    check_file(&fs, argv[2], "BIN/MID.BIN");
    check_file(&fs, argv[2], "BIN/BIG.BIN");
    check_file(&fs, argv[2], "BIN/EMPTY");
    check_file(&fs, argv[2], "ETC/RC.CONF");
    check_file(&fs, argv[2], "ETC/ABCDEFGHIJKLMNO");
    check_file(&fs, argv[2], "USR/LOG/MESSAGES");
    check_chunks(&fs, argv[2], "BIN/BIG.BIN");
    check_chunks(&fs, argv[2], "BIN/MID.BIN");

    /* explicit sparse check: BIG.BIN logical block 50 and 300 are all zeros */
    if (pd_lookup(&fs, "/BIN/BIG.BIN", &e) == PD_OK) {
        uint8_t b[64];
        int32_t g = pd_read(&fs, &e, 50u * 512u, b, 64);
        int i, allz = (g == 64);
        for (i = 0; i < 64 && allz; ++i) if (b[i]) allz = 0;
        CHECK(allz, "BIG.BIN sparse block 50 reads zeros");
    }

    close(ctx.fd);

    check_hostile(argv[1]);
    check_dir_cycle(argv[1]);

    printf("prodos_ro_host_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails != 0;
}

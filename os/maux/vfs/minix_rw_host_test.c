/* minix_rw_host_test.c -- differential RW stress test for the 65C02 Minix v2
 * VFS core (A2-547). Runs a full create/mkdir/write/truncate/unlink/rmdir/
 * rename/sync workload on an a2minix-built AND a /sbin/mkfs.minix-built image,
 * then requires cmd/a2minix fsck AND /sbin/fsck.minix -f to pass and every
 * surviving file to match `a2minix cat` byte-for-byte.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I. -o t minix_rw_host_test.c \
 *       minix_rw.c minix_ro.c
 *   ./t <workdir> <a2minix-binary>
 *
 * argv[1] must contain host.img (a2minix-built) and rev.img (mkfs.minix-built).
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "minix_rw.h"

#define NAME30 "0123456789abcdefghijklmnopqrst"  /* exactly 30 chars */

static int g_checks, g_fails;

#define CHECK(cond, ...) do { \
        g_checks++; \
        if (cond) { printf("ok: " __VA_ARGS__); } \
        else { g_fails++; printf("FAIL: " __VA_ARGS__); } \
        printf("\n"); \
    } while (0)

typedef struct { int fd; } blkctx_t;

static int file_read_blk(void *vctx, uint32_t blk, uint8_t *buf)
{
    blkctx_t *c = (blkctx_t *)vctx;
    ssize_t n = pread(c->fd, buf, MX_BLOCK512, (off_t)blk * (off_t)MX_BLOCK512);
    return n == (ssize_t)MX_BLOCK512 ? 0 : -1;
}
static int file_write_blk(void *vctx, uint32_t blk, const uint8_t *buf)
{
    blkctx_t *c = (blkctx_t *)vctx;
    ssize_t n = pwrite(c->fd, buf, MX_BLOCK512, (off_t)blk * (off_t)MX_BLOCK512);
    return n == (ssize_t)MX_BLOCK512 ? 0 : -1;
}

static int cat_expected(const char *a2minix, const char *img, const char *path,
                        uint8_t **out, uint32_t *len)
{
    char cmd[1024];
    FILE *f;
    size_t cap = 65536, n = 0;
    uint8_t *b;
    if (snprintf(cmd, sizeof cmd, "'%s' cat '%s' '%s'", a2minix, img, path) >= (int)sizeof cmd)
        return -1;
    f = popen(cmd, "r");
    if (!f)
        return -1;
    b = (uint8_t *)malloc(cap);
    if (!b) { pclose(f); return -1; }
    for (;;) {
        size_t r;
        if (n == cap) { uint8_t *nb; cap *= 2; nb = (uint8_t *)realloc(b, cap); if (!nb) { free(b); pclose(f); return -1; } b = nb; }
        r = fread(b + n, 1, cap - n, f);
        if (r == 0)
            break;
        n += r;
    }
    if (pclose(f) != 0) { free(b); return -1; }
    *out = b;
    *len = (uint32_t)n;
    return 0;
}

static int mkfile(mx_fs_t *fs, const char *path, const void *data, uint32_t len, uint16_t mode)
{
    uint16_t ino = 0;
    int e = mx_create(fs, path, mode, &ino);
    if (e)
        return e;
    if (len) {
        int32_t w = mx_write(fs, ino, 0, data, len);
        if (w != (int32_t)len)
            return MX_EIO;
    }
    return 0;
}

static void expect_bytes(const char *a2minix, const char *img, const char *path,
                         const uint8_t *want, uint32_t wantlen)
{
    uint8_t *got = NULL;
    uint32_t glen = 0;
    int e = cat_expected(a2minix, img, path, &got, &glen);
    CHECK(e == 0 && glen == wantlen && (wantlen == 0 || memcmp(got, want, wantlen) == 0),
          "a2minix cat %s byte-exact (%u vs %u)", path, glen, wantlen);
    free(got);
}

static void workload(const char *img, const char *a2minix, const char *tag)
{
    static uint8_t big[20 * 1024];
    blkctx_t ctx;
    mx_fs_t fs;
    uint16_t ino = 0;
    uint32_t i;
    int e;

    for (i = 0; i < sizeof big; ++i)
        big[i] = (uint8_t)((i * 7 + 3) & 0xFF);

    ctx.fd = open(img, O_RDWR);
    CHECK(ctx.fd >= 0, "%s: open %s", tag, img);
    if (ctx.fd < 0)
        return;
    e = mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx);
    CHECK(e == MX_OK, "%s: mx_mount_rw", tag);
    if (e != MX_OK) { close(ctx.fd); return; }
    CHECK(fs.s_magic == MX_MAGIC && fs.write_blk512 != 0, "%s: rw mount magic/write", tag);

    /* nested mkdirs */
    CHECK(mx_mkdir(&fs, "/bin", 0o755, &ino) == MX_OK, "%s: mkdir /bin", tag);
    CHECK(mx_mkdir(&fs, "/etc", 0o755, &ino) == MX_OK, "%s: mkdir /etc", tag);
    CHECK(mx_mkdir(&fs, "/usr", 0o755, &ino) == MX_OK, "%s: mkdir /usr", tag);
    CHECK(mx_mkdir(&fs, "/usr/log", 0o755, &ino) == MX_OK, "%s: mkdir /usr/log", tag);
    CHECK(mx_mkdir(&fs, "/tmp", 0o755, &ino) == MX_OK, "%s: mkdir /tmp", tag);
    CHECK(mx_mkdir(&fs, "/bin", 0o755, &ino) == MX_EEXIST, "%s: duplicate mkdir EEXIST", tag);
    CHECK(mx_mkdir(&fs, "/nope/x", 0o755, &ino) == MX_ENOENT, "%s: missing parent ENOENT", tag);
    CHECK(mx_mkdir(&fs, "/bin/0123456789012345678901234567890", 0o755, &ino) == MX_EINVAL,
          "%s: 31-char name EINVAL", tag);

    /* files */
    CHECK(mkfile(&fs, "/bin/hello", "hello, minix!\n", 14, 0o755) == 0, "%s: /bin/hello", tag);
    CHECK(mkfile(&fs, "/etc/rc.conf", "VIDMODE=80\nENABLE_DMESG=YES\n", 28, 0o644) == 0, "%s: /etc/rc.conf", tag);
    CHECK(mkfile(&fs, "/bin/empty", "", 0, 0o644) == 0, "%s: /bin/empty", tag);
    CHECK(mkfile(&fs, "/tmp/" NAME30, "n30-content\n", 12, 0o644) == 0, "%s: 30-char file", tag);
    CHECK(mkfile(&fs, "/usr/log/messages", "boot ok\nservice start\n", 22, 0o644) == 0, "%s: /usr/log/messages", tag);
    CHECK(mkfile(&fs, "/usr/big", big, sizeof big, 0o644) == 0, "%s: /usr/big 20 KiB", tag);
    CHECK(mx_create(&fs, "/bin/hello", 0o644, &ino) == MX_EEXIST, "%s: duplicate create EEXIST", tag);

    /* overwrite the middle (find inode via lookup) */
    {
        uint16_t bino = 0;
        mx_inode_t bin;
        uint8_t mid[100];
        int32_t w;
        CHECK(mx_lookup(&fs, "/usr/big", &bino, &bin) == MX_OK, "%s: lookup /usr/big", tag);
        for (i = 0; i < sizeof mid; ++i)
            mid[i] = (uint8_t)'X';
        w = mx_write(&fs, bino, 5000, mid, sizeof mid);
        CHECK(w == (int32_t)sizeof mid, "%s: overwrite middle", tag);
        memcpy(big + 5000, mid, sizeof mid);
    }

    /* truncate 20 KiB -> 3 KiB (frees the single-indirect block) and 28 -> 0 */
    {
        uint16_t bino = 0, rino = 0;
        mx_inode_t in;
        CHECK(mx_lookup(&fs, "/usr/big", &bino, &in) == MX_OK, "%s: lookup big for truncate", tag);
        CHECK(mx_truncate(&fs, bino, 3072) == MX_OK, "%s: truncate big to 3072", tag);
        CHECK(mx_lookup(&fs, "/usr/big", &bino, &in) == MX_OK && in.size == 3072,
              "%s: big size == 3072", tag);
        CHECK(mx_lookup(&fs, "/etc/rc.conf", &rino, &in) == MX_OK, "%s: lookup rc.conf", tag);
        CHECK(mx_truncate(&fs, rino, 0) == MX_OK, "%s: truncate rc.conf to 0", tag);
    }

    /* rename same-dir, then unlink; directory edge cases */
    CHECK(mx_rename_samedir(&fs, "/bin/hello", "/bin/hi") == MX_OK, "%s: rename hello->hi", tag);
    {
        uint16_t t = 0;
        mx_inode_t ti;
        CHECK(mx_lookup(&fs, "/bin/hello", &t, &ti) == MX_ENOENT, "%s: old name gone", tag);
        CHECK(mx_lookup(&fs, "/bin/hi", &t, &ti) == MX_OK, "%s: new name present", tag);
    }
    CHECK(mx_unlink(&fs, "/bin/hi") == MX_OK, "%s: unlink /bin/hi", tag);
    CHECK(mx_unlink(&fs, "/bin") == MX_EISDIR, "%s: unlink dir EISDIR", tag);
    CHECK(mx_rmdir(&fs, "/usr") == MX_ENOTEMPTY, "%s: rmdir non-empty ENOTEMPTY", tag);
    CHECK(mx_unlink(&fs, "/usr/log/messages") == MX_OK, "%s: unlink messages", tag);
    CHECK(mx_rmdir(&fs, "/usr/log") == MX_OK, "%s: rmdir empty /usr/log", tag);
    CHECK(mx_rmdir(&fs, "/") == MX_EINVAL, "%s: rmdir root EINVAL", tag);
    CHECK(mkfile(&fs, "/usr/keep", "keep\n", 5, 0o644) == 0, "%s: /usr/keep", tag);

    CHECK(mx_sync(&fs) == MX_OK, "%s: mx_sync", tag);
    CHECK(fs.cache_hits > 0 && fs.cache_misses > 0,
          "%s: cache hits=%lu misses=%lu", tag,
          (unsigned long)fs.cache_hits, (unsigned long)fs.cache_misses);
    close(ctx.fd);

    /* both fscks must agree the image is clean */
    {
        char cmd[1200];
        int rc;
        snprintf(cmd, sizeof cmd, "'%s' fsck '%s' >/dev/null 2>&1", a2minix, img);
        rc = system(cmd);
        CHECK(rc == 0, "%s: a2minix fsck clean (rc=%d)", tag, rc);
        snprintf(cmd, sizeof cmd, "/sbin/fsck.minix -f '%s' >/dev/null 2>&1", img);
        rc = system(cmd);
        CHECK(rc == 0, "%s: /sbin/fsck.minix -f clean (rc=%d)", tag, rc);
    }

    /* byte-exact surviving files */
    expect_bytes(a2minix, img, "/etc/rc.conf", (const uint8_t *)"", 0);
    expect_bytes(a2minix, img, "/bin/empty", (const uint8_t *)"", 0);
    expect_bytes(a2minix, img, "/tmp/" NAME30, (const uint8_t *)"n30-content\n", 12);
    expect_bytes(a2minix, img, "/usr/big", big, 3072);
    expect_bytes(a2minix, img, "/usr/keep", (const uint8_t *)"keep\n", 5);
    /* removed paths must not exist */
    {
        uint8_t *g = NULL;
        uint32_t gl = 0;
        CHECK(cat_expected(a2minix, img, "/bin/hi", &g, &gl) != 0, "%s: /bin/hi absent from cat", tag);
        free(g);
    }
}

int main(int argc, char **argv)
{
    char hostimg[512], revimg[512];
    const char *dir, *a2minix;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <workdir> <a2minix-binary>\n", argv[0]);
        return 2;
    }
    dir = argv[1];
    a2minix = argv[2];
    snprintf(hostimg, sizeof hostimg, "%s/host.img", dir);
    snprintf(revimg, sizeof revimg, "%s/rev.img", dir);

    workload(hostimg, a2minix, "a2minix-image");
    workload(revimg, a2minix, "mkfs.minix-image");

    printf("minix_rw_host_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails != 0;
}

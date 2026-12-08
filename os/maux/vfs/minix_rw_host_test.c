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

static uint32_t g_img_blocks512; /* set per hostile fixture */
static uint32_t g_oob;           /* block requests past the image */

static int file_read_blk(void *vctx, uint32_t blk, uint8_t *buf)
{
    blkctx_t *c = (blkctx_t *)vctx;
    ssize_t n;
    if (g_img_blocks512 && blk >= g_img_blocks512)
        g_oob++;
    n = pread(c->fd, buf, MX_BLOCK512, (off_t)blk * (off_t)MX_BLOCK512);
    return n == (ssize_t)MX_BLOCK512 ? 0 : -1;
}
static int file_write_blk(void *vctx, uint32_t blk, const uint8_t *buf)
{
    blkctx_t *c = (blkctx_t *)vctx;
    ssize_t n;
    if (g_img_blocks512 && blk >= g_img_blocks512)
        g_oob++;
    n = pwrite(c->fd, buf, MX_BLOCK512, (off_t)blk * (off_t)MX_BLOCK512);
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
    e = mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0);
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

/* A2-552 Fix 1: a regular file whose data begins with a crafted ".." dirent
 * must not be traversed; "." and ".." on a non-directory are ENOTDIR. */
static void check_crafted_dotdot(const char *dir, const char *a2minix)
{
    char img[512], cmd[1200];
    blkctx_t ctx;
    mx_fs_t fs;
    uint16_t ino = 0, t = 0;
    mx_inode_t ti;
    uint8_t craft[32];
    int e, rc;

    snprintf(img, sizeof img, "%s/craft.img", dir);
    snprintf(cmd, sizeof cmd, "'%s' mkfs -2 -n 30 -i 64 -z 256 '%s' >/dev/null 2>&1", a2minix, img);
    rc = system(cmd);
    CHECK(rc == 0, "craft: mkfs rc=%d", rc);
    memset(craft, 0, sizeof craft);
    craft[0] = 1; craft[1] = 0; craft[2] = '.'; craft[3] = '.';
    ctx.fd = open(img, O_RDWR);
    if (ctx.fd < 0) { CHECK(0, "craft: open"); return; }
    e = mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0);
    CHECK(e == MX_OK, "craft: mount_rw rc=%d", e);
    if (e != MX_OK) { close(ctx.fd); return; }
    CHECK(mx_create(&fs, "/crafted", 0o644, &ino) == 0, "craft: create /crafted");
    CHECK(mx_write(&fs, ino, 0, craft, 32) == 32, "craft: write dirent-shaped file");
    CHECK(mx_lookup(&fs, "/crafted/../etc", &t, &ti) == MX_ENOTDIR,
          "craft: lookup /crafted/../etc -> ENOTDIR");
    CHECK(mx_create(&fs, "/crafted/../pwn", 0o644, &ino) == MX_ENOTDIR,
          "craft: create /crafted/../pwn -> ENOTDIR");
    mx_sync(&fs);
    close(ctx.fd);
}

/* A2-552 Fix 2: components longer than MX_NAME_MAX must be rejected, not
 * wrapped modulo 256 into a skipped or truncated lookup. */
static void check_long_components(const char *dir, const char *a2minix)
{
    char img[512], cmd[1200], path[400];
    blkctx_t ctx;
    mx_fs_t fs;
    uint16_t ino = 0, t = 0;
    mx_inode_t ti;
    uint32_t i;
    int e, rc;

    snprintf(img, sizeof img, "%s/long.img", dir);
    snprintf(cmd, sizeof cmd, "'%s' mkfs -2 -n 30 -i 64 -z 256 '%s' >/dev/null 2>&1", a2minix, img);
    rc = system(cmd);
    CHECK(rc == 0, "long: mkfs rc=%d", rc);
    ctx.fd = open(img, O_RDWR);
    if (ctx.fd < 0) { CHECK(0, "long: open"); return; }
    e = mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0);
    CHECK(e == MX_OK, "long: mount_rw rc=%d", e);
    if (e != MX_OK) { close(ctx.fd); return; }
    CHECK(mx_create(&fs, "/hello", 0o644, &ino) == 0, "long: create /hello");
    CHECK(mx_write(&fs, ino, 0, "x", 1) == 1, "long: write /hello");

    path[0] = '/';
    for (i = 0; i < 256; ++i)
        path[1 + i] = 'a';
    strcpy(path + 257, "/hello");
    e = mx_lookup(&fs, path, &t, &ti);
    CHECK(e == MX_ENOENT, "long: 256-char component -> ENOENT (e=%d)", e);

    path[0] = '/';
    memcpy(path + 1, "hello", 5);
    for (i = 0; i < 256; ++i)
        path[6 + i] = 'b';
    path[261] = '\0';
    e = mx_lookup(&fs, path, &t, &ti);
    CHECK(e == MX_ENOENT, "long: 261-char (wraps to 5) -> ENOENT (e=%d)", e);
    close(ctx.fd);
}

/* A2-552 Fix 3: double-indirect (zone[8]) write path with enough zone churn
 * to evict cache slots during rw_alloc_zone; round-trip + fsck + truncate. */
static void check_double_indirect(const char *dir, const char *a2minix)
{
    enum { PAYLEN = 300 * 1024, GAP = 260 * 1024 };
    static uint8_t payload[PAYLEN];
    char img[512], cmd[1200];
    blkctx_t ctx;
    mx_fs_t fs;
    uint16_t ino = 0;
    mx_inode_t in;
    uint8_t *rd;
    uint32_t i, total = (uint32_t)GAP + (uint32_t)PAYLEN;
    int e, rc;
    int32_t g;

    snprintf(img, sizeof img, "%s/dind.img", dir);
    snprintf(cmd, sizeof cmd, "'%s' mkfs -2 -n 30 -i 352 -z 1024 '%s' >/dev/null 2>&1", a2minix, img);
    rc = system(cmd);
    CHECK(rc == 0, "dind: mkfs rc=%d", rc);
    for (i = 0; i < (uint32_t)PAYLEN; ++i)
        payload[i] = (uint8_t)((i * 31 + 17) & 0xFF);
    ctx.fd = open(img, O_RDWR);
    if (ctx.fd < 0) { CHECK(0, "dind: open"); return; }
    e = mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0);
    CHECK(e == MX_OK, "dind: mount_rw rc=%d", e);
    if (e != MX_OK) { close(ctx.fd); return; }
    CHECK(mx_create(&fs, "/dind", 0o644, &ino) == 0, "dind: create");
    g = mx_write(&fs, ino, (uint32_t)GAP, payload, (uint32_t)PAYLEN);
    CHECK(g == (int32_t)PAYLEN, "dind: write 300 KiB at 260 KiB (g=%d)", (int)g);
    CHECK(mx_read_inode(&fs, ino, &in) == MX_OK && in.zone[8] != 0,
          "dind: zone[8] allocated (0x%08lx)", (unsigned long)in.zone[8]);
    rd = (uint8_t *)malloc(total);
    if (rd) {
        int gapok = 1, payok;
        g = mx_read(&fs, &in, 0, rd, total);
        CHECK(g == (int32_t)total, "dind: readback length %d", (int)g);
        for (i = 0; i < (uint32_t)GAP; ++i)
            if (rd[i]) { gapok = 0; break; }
        CHECK(gapok, "dind: zero gap before payload");
        payok = (memcmp(rd + GAP, payload, PAYLEN) == 0);
        CHECK(payok, "dind: payload byte-exact");
        free(rd);
    }
    CHECK(mx_sync(&fs) == MX_OK, "dind: sync");
    close(ctx.fd);
    snprintf(cmd, sizeof cmd, "'%s' fsck '%s' >/dev/null 2>&1", a2minix, img);
    CHECK(system(cmd) == 0, "dind: a2minix fsck clean");
    snprintf(cmd, sizeof cmd, "/sbin/fsck.minix -f '%s' >/dev/null 2>&1", img);
    CHECK(system(cmd) == 0, "dind: /sbin/fsck.minix -f clean");

    ctx.fd = open(img, O_RDWR);
    if (ctx.fd < 0) { CHECK(0, "dind: reopen"); return; }
    e = mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0);
    CHECK(e == MX_OK, "dind: remount rc=%d", e);
    if (e != MX_OK) { close(ctx.fd); return; }
    CHECK(mx_truncate(&fs, ino, 0) == MX_OK, "dind: truncate to 0");
    CHECK(mx_read_inode(&fs, ino, &in) == MX_OK && in.size == 0 && in.zone[8] == 0,
          "dind: zone[8] reclaimed after truncate");
    CHECK(mx_sync(&fs) == MX_OK, "dind: resync");
    close(ctx.fd);
    snprintf(cmd, sizeof cmd, "'%s' fsck '%s' >/dev/null 2>&1", a2minix, img);
    CHECK(system(cmd) == 0, "dind: a2minix fsck clean after truncate");
    snprintf(cmd, sizeof cmd, "/sbin/fsck.minix -f '%s' >/dev/null 2>&1", img);
    CHECK(system(cmd) == 0, "dind: /sbin/fsck.minix -f clean after truncate");
}


/* A2-566 item 2: an out-of-range zone[8] must never be read/freed. */
static void check_zone8_hostile(const char *dir, const char *a2minix)
{
    char img[512], cmd[1200];
    blkctx_t ctx;
    mx_fs_t fs;
    uint16_t ino = 0;
    mx_inode_t in;
    long ioff;
    ssize_t wn;
    uint8_t b[4];

    snprintf(img, sizeof img, "%s/z8.img", dir);
    snprintf(cmd, sizeof cmd, "'%s' mkfs -2 -n 30 -i 352 -z 1024 '%s' >/dev/null 2>&1", a2minix, img);
    CHECK(system(cmd) == 0, "z8: mkfs");

    ctx.fd = open(img, O_RDWR);
    if (ctx.fd < 0) { CHECK(0, "z8: open"); return; }
    CHECK(mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0) == MX_OK, "z8: mount");
    CHECK(mx_create(&fs, "/hostile", 0o644, &ino) == 0, "z8: create");
    CHECK(mx_write(&fs, ino, 0, "x", 1) == 1, "z8: write");
    CHECK(mx_lookup(&fs, "/hostile", &ino, &in) == MX_OK, "z8: lookup");
    ioff = ((long)2 + fs.s_imap_blocks + fs.s_zmap_blocks) * 1024 + ((long)ino - 1) * 64;
    mx_sync(&fs);
    close(ctx.fd);

    /* patch inode zone[8] to 0xFFFF */
    ctx.fd = open(img, O_RDWR);
    b[0] = 0xFF; b[1] = 0xFF; b[2] = 0; b[3] = 0;
    wn = pwrite(ctx.fd, b, 4, ioff + 24 + 8 * 4);
    (void)wn;
    close(ctx.fd);

    g_img_blocks512 = (1024u * 1024u) / MX_BLOCK512;
    g_oob = 0;
    ctx.fd = open(img, O_RDWR);
    CHECK(mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0) == MX_OK, "z8: remount");
    CHECK(mx_read_inode(&fs, ino, &in) == MX_OK && in.zone[8] == 0xFFFFu,
          "z8: inode zone[8]=0xFFFF");
    {
        int e = mx_unlink(&fs, "/hostile");
        (void)e;
    }
    CHECK(g_oob == 0, "z8: unlink with out-of-range zone[8] -> 0 OOB callbacks (oob=%u)", g_oob);
    mx_sync(&fs);
    close(ctx.fd);
    snprintf(cmd, sizeof cmd, "'%s' fsck '%s' >/dev/null 2>&1", a2minix, img);
    CHECK(system(cmd) == 0, "z8: a2minix fsck clean after unlink");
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

    check_crafted_dotdot(dir, a2minix);
    check_long_components(dir, a2minix);
    check_double_indirect(dir, a2minix);
    check_zone8_hostile(dir, a2minix);

    printf("minix_rw_host_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails != 0;
}

/* minix_ro_host_test.c -- differential host test for the 65C02 read-only
 * Minix v2 VFS core (A2-545). Builds images with cmd/a2minix and
 * /sbin/mkfs.minix, then checks mx_mount / mx_lookup / mx_readdir / mx_read
 * byte-for-byte against `a2minix cat`.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -o t minix_ro_host_test.c
 *   ./t <workdir> <a2minix-binary>
 *
 * argv[1] must contain host.img (a2minix-built) and rev.img (mkfs.minix-built);
 * the same host files a2minix imported are regenerated here for cross-checking.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "minix_ro.h"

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
static uint32_t g_rd_oob;        /* block requests past the image */

static int file_read_blk(void *vctx, uint32_t blk, uint8_t *buf)
{
    blkctx_t *c = (blkctx_t *)vctx;
    ssize_t n;
    if (g_img_blocks512 && blk >= g_img_blocks512)
        g_rd_oob++;
    n = pread(c->fd, buf, MX_BLOCK512, (off_t)blk * (off_t)MX_BLOCK512);
    return n == (ssize_t)MX_BLOCK512 ? 0 : -1;
}

static int open_mount(mx_fs_t *fs, blkctx_t *ctx, const char *path, int rdwr)
{
    ctx->fd = open(path, rdwr ? O_RDWR : O_RDONLY);
    if (ctx->fd < 0)
        return -1;
    return mx_mount(fs, file_read_blk, ctx, 0);
}

static int read_all(mx_fs_t *fs, const mx_inode_t *in, uint8_t **out, uint32_t *len)
{
    uint32_t sz = in->size;
    uint8_t *b = (uint8_t *)malloc(sz ? sz : 1);
    int32_t got;
    if (!b)
        return -1;
    got = mx_read(fs, in, 0, b, sz);
    if (got < 0) {
        free(b);
        return -1;
    }
    *out = b;
    *len = (uint32_t)got;
    return 0;
}

static int cat_expected(const char *a2minix, const char *img, const char *path,
                        uint8_t **out, uint32_t *len)
{
    char cmd[1024];
    FILE *f;
    size_t cap = 65536, n = 0;
    uint8_t *b;
    int rc;

    if (snprintf(cmd, sizeof cmd, "'%s' cat '%s' '%s'", a2minix, img, path) >= (int)sizeof cmd)
        return -1;
    f = popen(cmd, "r");
    if (!f)
        return -1;
    b = (uint8_t *)malloc(cap);
    if (!b) { pclose(f); return -1; }
    for (;;) {
        size_t r;
        if (n == cap) {
            uint8_t *nb;
            cap *= 2;
            nb = (uint8_t *)realloc(b, cap);
            if (!nb) { free(b); pclose(f); return -1; }
            b = nb;
        }
        r = fread(b + n, 1, cap - n, f);
        if (r == 0)
            break;
        n += r;
    }
    rc = pclose(f);
    if (rc != 0) {
        free(b);
        return -1;
    }
    *out = b;
    *len = (uint32_t)n;
    return 0;
}

static void check_file(const char *a2minix, const char *img, mx_fs_t *fs, const char *path)
{
    uint16_t ino = 0;
    mx_inode_t in;
    uint8_t *mine = NULL, *ref = NULL;
    uint32_t mlen = 0, rlen = 0;
    int e, re, ce;

    e = mx_lookup(fs, path, &ino, &in);
    CHECK(e == MX_OK, "lookup %s (e=%d)", path, e);
    if (e != MX_OK)
        return;
    re = read_all(fs, &in, &mine, &mlen);
    ce = cat_expected(a2minix, img, path, &ref, &rlen);
    CHECK(re == 0 && ce == 0, "read+cat %s", path);
    if (re == 0 && ce == 0) {
        CHECK(mlen == rlen && (mlen == 0 || memcmp(mine, ref, mlen) == 0),
              "byte-exact %s (mine=%u ref=%u)", path, mlen, rlen);
    }
    free(mine);
    free(ref);
}

static void check_read_chunks(const char *a2minix, const char *img, mx_fs_t *fs, const char *path)
{
    uint16_t ino = 0;
    mx_inode_t in;
    uint8_t *ref = NULL;
    uint32_t rlen = 0, off;
    int e;

    e = mx_lookup(fs, path, &ino, &in);
    if (e != MX_OK) { CHECK(0, "chunked lookup %s", path); return; }
    if (cat_expected(a2minix, img, path, &ref, &rlen) != 0) { CHECK(0, "chunked cat %s", path); return; }

    /* 1-byte reads, unaligned start */
    {
        uint32_t bad = 0;
        for (off = 0; off < rlen; ++off) {
            uint8_t b = 0xEE;
            int32_t g = mx_read(fs, &in, off, &b, 1);
            if (g != 1 || b != ref[off])
                ++bad;
            if (bad > 5)
                break;
        }
        CHECK(bad == 0, "1-byte unaligned read %s (%u bytes, %u bad)", path, rlen, bad);
    }
    /* 37-byte chunked reads */
    {
        uint32_t pos = 0, bad = 0;
        while (pos < rlen) {
            uint8_t buf[37];
            uint32_t want = rlen - pos < 37 ? rlen - pos : 37;
            int32_t g = mx_read(fs, &in, pos, buf, 37);
            if (g != (int32_t)want || memcmp(buf, ref + pos, want) != 0)
                ++bad;
            pos += want;
        }
        CHECK(bad == 0, "37-byte chunked read %s (%u chunks bad)", path, bad);
    }
    /* 1025-byte chunked reads (cross-zone boundary) */
    {
        uint32_t pos = 0, bad = 0;
        while (pos < rlen) {
            uint8_t buf[1025];
            uint32_t want = rlen - pos < 1025 ? rlen - pos : 1025;
            int32_t g = mx_read(fs, &in, pos, buf, 1025);
            if (g != (int32_t)want || memcmp(buf, ref + pos, want) != 0)
                ++bad;
            pos += want;
        }
        CHECK(bad == 0, "1025-byte chunked read %s (%u chunks bad)", path, bad);
    }
    /* EOF clamp: offset inside, len way past end */
    {
        uint8_t buf[16];
        int32_t g = mx_read(fs, &in, rlen > 4 ? rlen - 4 : 0, buf, 4096u);
        uint32_t want = rlen > 4 ? 4 : rlen;
        CHECK(g == (int32_t)want, "EOF clamp %s (got %d want %u)", path, (int)g, want);
    }
    /* offset past end */
    {
        uint8_t b;
        int32_t g = mx_read(fs, &in, rlen + 1, &b, 1);
        CHECK(g == 0, "offset past EOF %s (got %d)", path, (int)g);
    }
    free(ref);
}

static void check_corrupt_magic(const char *dir)
{
    char src[512], dst[512];
    mx_fs_t fs;
    blkctx_t ctx;
    uint8_t zero[2] = {0, 0};

    snprintf(src, sizeof src, "%s/host.img", dir);
    snprintf(dst, sizeof dst, "%s/badmagic.img", dir);
    {
        FILE *in = fopen(src, "rb"), *out = fopen(dst, "wb");
        char buf[4096];
        size_t n;
        if (!in || !out) { CHECK(0, "copy for bad-magic"); if (in) fclose(in); if (out) fclose(out); return; }
        while ((n = fread(buf, 1, sizeof buf, in)) > 0)
            fwrite(buf, 1, n, out);
        fclose(in);
        fclose(out);
    }
    {
        int fd = open(dst, O_RDWR);
        if (fd < 0) { CHECK(0, "open badmagic.img"); return; }
        if (pwrite(fd, zero, 2, 1024 + 16) != 2) { CHECK(0, "corrupt magic"); close(fd); return; }
        close(fd);
    }
    CHECK(open_mount(&fs, &ctx, dst, 0) != MX_OK, "mx_mount rejects bad magic");
    if (ctx.fd >= 0)
        close(ctx.fd);
}

/* Patch zone[1] of the first regular file reached to create a sparse hole, then
 * verify mx_read returns zeros and the surrounding data is preserved. */
static void check_sparse_hole(const char *a2minix, const char *dir)
{
    char src[512], dst[512];
    mx_fs_t fs;
    blkctx_t ctx;
    uint16_t ino = 0;
    mx_inode_t in;
    uint8_t *ref = NULL;
    uint32_t rlen = 0;
    off_t inode_off;
    uint8_t zeroz[4] = {0, 0, 0, 0};

    snprintf(src, sizeof src, "%s/host.img", dir);
    snprintf(dst, sizeof dst, "%s/sparse.img", dir);
    {
        FILE *in = fopen(src, "rb"), *out = fopen(dst, "wb");
        char buf[4096];
        size_t n;
        if (!in || !out) { CHECK(0, "copy for sparse"); if (in) fclose(in); if (out) fclose(out); return; }
        while ((n = fread(buf, 1, sizeof buf, in)) > 0)
            fwrite(buf, 1, n, out);
        fclose(in);
        fclose(out);
    }
    if (open_mount(&fs, &ctx, src, 0) != MX_OK) { CHECK(0, "sparse: mount src"); return; }
    if (mx_lookup(&fs, "/usr/share/big", &ino, &in) != MX_OK) { CHECK(0, "sparse: lookup big"); close(ctx.fd); return; }
    if (cat_expected(a2minix, src, "/usr/share/big", &ref, &rlen) != 0) { CHECK(0, "sparse: cat big"); close(ctx.fd); return; }
    close(ctx.fd);

    /* on-disk inode byte offset: (2 + imap + zmap) * 1024 + (ino-1)*64 */
    inode_off = ((off_t)2 + (off_t)fs.s_imap_blocks + (off_t)fs.s_zmap_blocks) * 1024
              + ((off_t)ino - 1) * 64;
    {
        int fd = open(dst, O_RDWR);
        if (fd < 0) { CHECK(0, "sparse: open dst"); free(ref); return; }
        /* zone[1] lives at inode offset 24 + 1*4 = 28 */
        if (pwrite(fd, zeroz, 4, inode_off + 28) != 4) { CHECK(0, "sparse: patch"); close(fd); free(ref); return; }
        close(fd);
    }
    {
        mx_fs_t sfs;
        blkctx_t sctx;
        mx_inode_t sin;
        uint8_t buf[1024];
        int32_t g;
        if (open_mount(&sfs, &sctx, dst, 0) != MX_OK) { CHECK(0, "sparse: remount"); free(ref); return; }
        if (mx_lookup(&sfs, "/usr/share/big", &ino, &sin) != MX_OK) { CHECK(0, "sparse: relookup"); close(sctx.fd); free(ref); return; }
        g = mx_read(&sfs, &sin, 1024, buf, 1024);
        {
            int allzero = (g == 1024);
            int i;
            for (i = 0; i < 1024 && allzero; ++i)
                if (buf[i] != 0)
                    allzero = 0;
            CHECK(allzero, "sparse hole reads as zeros (got %d)", (int)g);
        }
        /* first block (bytes 0..1023) unchanged */
        g = mx_read(&sfs, &sin, 0, buf, 1024);
        CHECK(g == 1024 && memcmp(buf, ref, 1024) == 0, "sparse: block 0 preserved");
        close(sctx.fd);
    }
    free(ref);
}

static void check_readdir_root(mx_fs_t *fs)
{
    uint16_t ino = 0;
    mx_inode_t root;
    mx_dirent_t de;
    uint32_t pos = 0;
    int r, saw_bin = 0, saw_etc = 0, saw_usr = 0, saw_tmp = 0, count = 0;

    if (mx_lookup(fs, "/", &ino, &root) != MX_OK) { CHECK(0, "readdir: lookup /"); return; }
    while ((r = mx_readdir(fs, &root, &pos, &de)) == 1) {
        ++count;
        if (strcmp(de.name, "bin") == 0) saw_bin = 1;
        if (strcmp(de.name, "etc") == 0) saw_etc = 1;
        if (strcmp(de.name, "usr") == 0) saw_usr = 1;
        if (strcmp(de.name, "tmp") == 0) saw_tmp = 1;
    }
    CHECK(r == 0, "readdir / clean EOF");
    CHECK(count >= 4 && saw_bin && saw_etc && saw_usr && saw_tmp,
          "readdir / saw bin/etc/usr/tmp (%d entries)", count);

    /* A2-1388 names-only fast path: same names+inos, same order, as the
     * per-entry mx_readdir walk -- and no inode fetch is needed to get
     * them (the callback never calls mx_read_inode). */
    {
        struct { char names[64][MX_NAME_MAX + 1]; uint16_t inos[64]; int n; int stop_at; } acc;
        extern int mx_names_collect(void *, const mx_dirent_t *);
        int n2, same = 1, idx = 0;
        mx_dirent_t de2;
        uint32_t pos2 = 0;
        memset(&acc, 0, sizeof acc);
        acc.stop_at = -1;
        n2 = mx_readdir_names(fs, &root, mx_names_collect, &acc);
        while (mx_readdir(fs, &root, &pos2, &de2) == 1) {
            if (idx >= acc.n || strcmp(acc.names[idx], de2.name) != 0 ||
                acc.inos[idx] != de2.ino)
                same = 0;
            ++idx;
        }
        CHECK(n2 == count && acc.n == count && same && idx == count,
              "readdir_names / == readdir names+inos in order (%d vs %d, same=%d)",
              n2, count, same);
        /* early stop: deliver 2 then stop */
        {
            struct { char names[64][MX_NAME_MAX + 1]; uint16_t inos[64]; int n; int stop_at; } acc2;
            extern int mx_names_collect(void *, const mx_dirent_t *);
            int n3;
            memset(&acc2, 0, sizeof acc2);
            acc2.stop_at = 2;
            n3 = mx_readdir_names(fs, &root, mx_names_collect, &acc2);
            CHECK(n3 == 2 && acc2.n == 2, "readdir_names early-stop == 2 (%d)", n3);
        }
        /* non-directory rejected */
        {
            uint16_t fino = 0;
            mx_inode_t fin;
            extern int mx_names_collect(void *, const mx_dirent_t *);
            if (mx_lookup(fs, "/bin/hello", &fino, &fin) == MX_OK)
                CHECK(mx_readdir_names(fs, &fin, mx_names_collect, &acc) == MX_ENOTDIR,
                      "readdir_names on file -> ENOTDIR");
        }
    }
}

int mx_names_collect(void *vctx, const mx_dirent_t *ent)
{
    struct { char names[64][MX_NAME_MAX + 1]; uint16_t inos[64]; int n; int stop_at; } *acc = vctx;
    if (acc->n < 64) {
        size_t len = strlen(ent->name);
        if (len > MX_NAME_MAX) len = MX_NAME_MAX;
        memcpy(acc->names[acc->n], ent->name, len);
        acc->names[acc->n][len] = '\0';
        acc->inos[acc->n] = ent->ino;
    }
    acc->n++;
    return (acc->stop_at >= 0 && acc->n >= acc->stop_at) ? 1 : 0;
}

static void check_lookup_edges(mx_fs_t *fs)
{
    uint16_t ino = 0;
    mx_inode_t in;
    int e;

    e = mx_lookup(fs, "/", &ino, &in);
    CHECK(e == MX_OK && ino == 1 && mx_is_dir(&in), "lookup / -> inode 1 dir");
    e = mx_lookup(fs, "/.", &ino, &in);
    CHECK(e == MX_OK && ino == 1, "lookup /. -> root");
    e = mx_lookup(fs, "/bin/..", &ino, &in);
    CHECK(e == MX_OK && ino == 1, "lookup /bin/.. -> root");
    e = mx_lookup(fs, "//bin///hello", &ino, &in);
    CHECK(e == MX_OK && mx_is_reg(&in), "lookup //bin///hello");
    e = mx_lookup(fs, "/bin/hello/", &ino, &in);
    CHECK(e == MX_OK && mx_is_reg(&in), "lookup trailing slash");
    e = mx_lookup(fs, "/bin", &ino, &in);
    CHECK(e == MX_OK && mx_is_dir(&in), "lookup /bin -> dir");
    e = mx_lookup(fs, "/bin/hello/x", &ino, &in);
    CHECK(e == MX_ENOTDIR, "lookup through file -> ENOTDIR (%d)", e);
    e = mx_lookup(fs, "/nope", &ino, &in);
    CHECK(e == MX_ENOENT, "lookup missing -> ENOENT (%d)", e);
    e = mx_lookup(fs, "bin", &ino, &in);
    CHECK(e == MX_EINVAL, "relative path -> EINVAL (%d)", e);
}

/* A2-552 Fix 4: with all valid cache slots at age 0xFF, mx_pick_victim must
 * still choose a victim (<=) rather than return -1. */
static void check_cache_tiebreak(const char *img)
{
    blkctx_t ctx;
    mx_fs_t fs;
    int i;

    ctx.fd = open(img, O_RDONLY);
    if (ctx.fd < 0) { CHECK(0, "tiebreak: open"); return; }
    if (mx_mount(&fs, file_read_blk, &ctx, 0) != MX_OK) {
        CHECK(0, "tiebreak: mount");
        close(ctx.fd);
        return;
    }
    for (i = 0; i < (int)MX_CACHE_SLOTS; ++i) {
        fs.cache[i].valid = 1;
        fs.cache[i].dirty = 0;
        fs.cache[i].age = 0xFF;
        fs.cache[i].zone = (uint32_t)0xFFFFFFF0u + (uint32_t)i; /* never requested */
    }
    fs.lru_tick = 0xFF;
    CHECK(mx_cache_get(&fs, (uint32_t)fs.s_firstdatazone) != 0,
          "cache all-255 ages still select a victim");
    close(ctx.fd);
}


static void patch32(int fd, long off, uint32_t v)
{
    uint8_t b[4];
    ssize_t n;
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
    n = pwrite(fd, b, 4, off);
    (void)n;
}
static void patch16(int fd, long off, uint16_t v)
{
    uint8_t b[2];
    ssize_t n;
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    n = pwrite(fd, b, 2, off);
    (void)n;
}

/* A2-561: hostile-image fixtures. Each rebuilds a clean image, corrupts one
 * zone/inode/superblock field, and asserts the core returns MX_EIO (or the
 * inode error) WITHOUT issuing an out-of-range block callback. */
static void check_hostile(const char *dir, const char *a2minix)
{
    char img[512], hostf[512], man[512], cmd[4096];
    int fd; blkctx_t ctx; mx_fs_t fs; mx_inode_t in, root;
    uint16_t ino = 0;
    long itab, ioff, doff;
    uint8_t b[128];
    uint16_t vz0, vz7;
    int32_t r;
    unsigned i;

    snprintf(img, sizeof img, "%s/hostile.img", dir);
    snprintf(hostf, sizeof hostf, "%s/bad.bin", dir);
    snprintf(man, sizeof man, "%s/bad.man", dir);
    {
        FILE *f = fopen(hostf, "wb");
        for (i = 0; i < 16u * 1024u; ++i)
            fputc((int)((i * 3u + 1u) & 0xffu), f);
        fclose(f);
    }
    {
        FILE *f = fopen(man, "w");
        fprintf(f, "%s /BAD 0644\n", hostf);
        fclose(f);
    }
    g_img_blocks512 = (1024u * 1024u) / MX_BLOCK512;

    /* Probe the clean layout once to learn the inode number and offsets. */
    snprintf(cmd, sizeof cmd,
             "'%s' mkfs -2 -n 30 -i 352 -z 1024 '%s' >/dev/null 2>&1 && "
             "'%s' import '%s' '%s' >/dev/null 2>&1", a2minix, img, a2minix, man, img);
    CHECK(system(cmd) == 0, "hostile: build clean image");
    ctx.fd = open(img, O_RDWR);
    if (ctx.fd < 0 || mx_mount(&fs, file_read_blk, &ctx, 0) != MX_OK) {
        CHECK(0, "hostile: mount clean");
        if (ctx.fd >= 0) close(ctx.fd);
        return;
    }
    CHECK(mx_lookup(&fs, "/BAD", &ino, &in) == MX_OK, "hostile: find /BAD inode=%u", ino);
    itab = ((long)2 + fs.s_imap_blocks + fs.s_zmap_blocks) * 1024;
    ioff = itab + ((long)ino - 1) * 64;
    vz0 = (uint16_t)in.zone[0];
    vz7 = (uint16_t)in.zone[7];
    CHECK(vz0 >= fs.s_firstdatazone && vz0 < fs.s_zones, "hostile: /BAD zone[0]=%u", vz0);
    CHECK(mx_read_inode(&fs, 1, &root) == MX_OK, "hostile: root inode");
    doff = (long)root.zone[0] * 1024;
    /* locate the BAD dirent offset in the root directory block */
    {
        long bad_off = -1;
        if (pread(ctx.fd, b, sizeof b, doff) > 0) {
            for (i = 0; i + 4 < sizeof b; ++i)
                if (b[i] == 'B' && b[i + 1] == 'A' && b[i + 2] == 'D')
                    bad_off = doff + (long)i - 2; /* entry start: u16 ino then name */
        }
        if (bad_off >= 0)
            doff = bad_off; /* reuse doff as the dirent offset */
        else
            doff = -1;
    }
    close(ctx.fd);

    /* Variant A: direct zone[0] >= s_zones */
    CHECK(system(cmd) == 0, "hostile A: rebuild");
    fd = open(img, O_RDWR);
    patch32(fd, ioff + 24, 0xFFFFu);
    close(fd);
    open_mount(&fs, &ctx, img, 0);
    g_rd_oob = 0;
    if (mx_lookup(&fs, "/BAD", &ino, &in) == MX_OK)
        r = mx_read(&fs, &in, 0, b, 64);
    else
        r = MX_EIO;
    CHECK(r == MX_EIO && g_rd_oob == 0, "hostile A: zone[0]>=s_zones -> EIO, 0 OOB callbacks (oob=%u)", g_rd_oob);
    close(ctx.fd);

    /* Variant B: indirect entry >= s_zones */
    CHECK(system(cmd) == 0, "hostile B: rebuild");
    fd = open(img, O_RDWR);
    CHECK(vz7 != 0, "hostile B: /BAD has an indirect block");
    if (vz7 && vz7 < fs.s_zones)
        patch32(fd, (long)vz7 * 1024 + 0, 0xFFFFu); /* logical block 7 = indirect index 0 */
    close(fd);
    open_mount(&fs, &ctx, img, 0);
    g_rd_oob = 0;
    if (mx_lookup(&fs, "/BAD", &ino, &in) == MX_OK)
        r = mx_read(&fs, &in, 7u * 1024u, b, 64);
    else
        r = MX_EIO;
    CHECK(r == MX_EIO && g_rd_oob == 0, "hostile B: indirect>=s_zones -> EIO, 0 OOB callbacks (oob=%u)", g_rd_oob);
    close(ctx.fd);

    /* Variant C: direct zone below firstdatazone */
    CHECK(system(cmd) == 0, "hostile C: rebuild");
    fd = open(img, O_RDWR);
    patch32(fd, ioff + 24, 1u);
    close(fd);
    open_mount(&fs, &ctx, img, 0);
    g_rd_oob = 0;
    if (mx_lookup(&fs, "/BAD", &ino, &in) == MX_OK)
        r = mx_read(&fs, &in, 0, b, 64);
    else
        r = MX_EIO;
    CHECK(r == MX_EIO && g_rd_oob == 0, "hostile C: zone<firstdata -> EIO, 0 OOB callbacks (oob=%u)", g_rd_oob);
    close(ctx.fd);

    /* Variant D: dirent naming an inode > s_ninodes */
    CHECK(system(cmd) == 0, "hostile D: rebuild");
    fd = open(img, O_RDWR);
    if (doff >= 0)
        patch16(fd, doff, 5000u);
    close(fd);
    open_mount(&fs, &ctx, img, 0);
    g_rd_oob = 0;
    {
        uint16_t t = 0; mx_inode_t ti;
        r = mx_lookup(&fs, "/BAD", &t, &ti);
    }
    CHECK(doff >= 0 && r == MX_EINVAL && g_rd_oob == 0,
          "hostile D: dirent ino>s_ninodes -> EINVAL, 0 OOB callbacks (r=%d oob=%u)", (int)r, g_rd_oob);
    close(ctx.fd);

    /* Variant E: superblock s_zones far exceeds the image; an inode zone passes
     * the (lying) bound but the block callback fails -> EIO, fail-closed. */
    CHECK(system(cmd) == 0, "hostile E: rebuild");
    fd = open(img, O_RDWR);
    {
        ssize_t wn;
        uint8_t sz[4];
        sz[0] = 0x00; sz[1] = 0x00; sz[2] = 0x04; sz[3] = 0x00; /* 0x00040000 */
        wn = pwrite(fd, sz, 4, 1024 + 20);
        (void)wn;
    }
    patch32(fd, ioff + 24, 3000u); /* < fake s_zones, >= image blocks */
    close(fd);
    open_mount(&fs, &ctx, img, 0);
    g_rd_oob = 0;
    CHECK(fs.s_zones == 0x00040000u, "hostile E: fake s_zones=%lu", (unsigned long)fs.s_zones);
    if (mx_lookup(&fs, "/BAD", &ino, &in) == MX_OK)
        r = mx_read(&fs, &in, 0, b, 64);
    else
        r = MX_EIO;
    CHECK(r == MX_EIO && g_rd_oob > 0, "hostile E: lying s_zones -> EIO via callback (oob=%u)", g_rd_oob);
    close(ctx.fd);

    /* Variant F: lying s_zones + dev_blocks supplied -> rejected at mount, no I/O. */
    CHECK(system(cmd) == 0, "hostile F: rebuild");
    fd = open(img, O_RDWR);
    {
        ssize_t wn;
        uint8_t sz[4];
        sz[0] = 0x00; sz[1] = 0x00; sz[2] = 0x04; sz[3] = 0x00; /* 0x00040000 */
        wn = pwrite(fd, sz, 4, 1024 + 20);
        (void)wn;
    }
    close(fd);
    g_rd_oob = 0;
    ctx.fd = open(img, O_RDONLY);
    CHECK(mx_mount(&fs, file_read_blk, &ctx, g_img_blocks512) == MX_EINVAL && g_rd_oob == 0,
          "hostile F: lying s_zones + dev_blocks -> EINVAL at mount, 0 OOB (oob=%u)", g_rd_oob);
    close(ctx.fd);

    /* Variant G: a correct image mounts when dev_blocks equals its exact size. */
    CHECK(system(cmd) == 0, "hostile G: rebuild");
    g_rd_oob = 0;
    ctx.fd = open(img, O_RDONLY);
    CHECK(mx_mount(&fs, file_read_blk, &ctx, g_img_blocks512) == MX_OK && g_rd_oob == 0,
          "hostile G: exact dev_blocks mounts (s_zones=%lu)", (unsigned long)fs.s_zones);
    close(ctx.fd);
}

int main(int argc, char **argv)
{
    char hostimg[512], revimg[512];
    const char *dir, *a2minix;
    mx_fs_t fs;
    blkctx_t ctx;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <workdir> <a2minix-binary>\n", argv[0]);
        return 2;
    }
    dir = argv[1];
    a2minix = argv[2];
    snprintf(hostimg, sizeof hostimg, "%s/host.img", dir);
    snprintf(revimg, sizeof revimg, "%s/rev.img", dir);

    /* --- a2minix-built image --- */
    CHECK(open_mount(&fs, &ctx, hostimg, 0) == MX_OK, "mx_mount(host.img)");
    if (ctx.fd < 0) {
        printf("host test: %d checks, %d FAILURES\n", g_checks, g_fails + 1);
        return 1;
    }
    CHECK(fs.s_magic == MX_MAGIC, "superblock magic 0x%04x", (unsigned)fs.s_magic);
    CHECK(fs.s_firstdatazone == 26 && fs.s_ninodes == 352 && fs.s_zones == 1024,
          "geometry ninodes=%u firstdata=%u zones=%u",
          (unsigned)fs.s_ninodes, (unsigned)fs.s_firstdatazone, (unsigned)fs.s_zones);

    check_lookup_edges(&fs);
    check_readdir_root(&fs);
    check_file(a2minix, hostimg, &fs, "/bin/hello");
    check_file(a2minix, hostimg, &fs, "/etc/rc.conf");
    check_file(a2minix, hostimg, &fs, "/bin/empty");
    check_file(a2minix, hostimg, &fs, "/tmp/" NAME30);
    check_file(a2minix, hostimg, &fs, "/usr/log/messages");
    check_file(a2minix, hostimg, &fs, "/usr/share/big");
    check_read_chunks(a2minix, hostimg, &fs, "/usr/share/big");
    CHECK(fs.cache_hits > 0, "LRU cache hits > 0 (%lu)", (unsigned long)fs.cache_hits);
    CHECK(fs.cache_misses > 0, "LRU cache misses > 0 (%lu)", (unsigned long)fs.cache_misses);
    close(ctx.fd);

    check_corrupt_magic(dir);
    check_sparse_hole(a2minix, dir);
    check_cache_tiebreak(hostimg);
    check_hostile(dir, a2minix);

    /* --- mkfs.minix-built image --- */
    {
        mx_fs_t rfs;
        blkctx_t rctx;
        mx_inode_t root;
        uint16_t ino = 0;
        mx_dirent_t de;
        uint32_t pos = 0;
        int r, cnt = 0;
        CHECK(open_mount(&rfs, &rctx, revimg, 0) == MX_OK, "mx_mount(rev.img / mkfs.minix)");
        if (rctx.fd >= 0) {
            CHECK(rfs.s_magic == MX_MAGIC, "rev magic 0x%04x", (unsigned)rfs.s_magic);
            CHECK(mx_lookup(&rfs, "/", &ino, &root) == MX_OK, "rev lookup /");
            while ((r = mx_readdir(&rfs, &root, &pos, &de)) == 1)
                ++cnt;
            CHECK(r == 0 && cnt == 2, "rev readdir / = . and .. then EOF (r=%d cnt=%d)", r, cnt);
            close(rctx.fd);
        }
    }

    printf("minix_ro_host_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails != 0;
}

/* minix_root_host_test.c -- HOST round-trip smoke for the A2-729 populated
 * Minix v2 root image (build/disks/maux-root.minix), against the tree's own
 * 65C02 Minix v2 RW core. Mounts RW, stats the Phase-5 landmarks, reads
 * /bin/httpget byte-exact against its staged bin, writes+syncs a multi-zone
 * file under /tmp, reads it back, unlinks it, and syncs clean (the caller
 * then proves the mutated copy with a2minix fsck + fsck.minix -f).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I. -o t minix_root_host_test.c \
 *       minix_rw.c minix_ro.c
 *   ./t <image-copy> <staged-httpget.bin>
 *
 * argv[1] is a disposable COPY of maux-root.minix (the smoke writes).
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "minix_rw.h"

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

static void expect_mode(mx_fs_t *fs, const char *path, unsigned want_perm, int want_dir)
{
    uint16_t ino;
    mx_inode_t in;
    int e = mx_lookup(fs, path, &ino, &in);

    CHECK(e == MX_OK, "%s: lookup", path);
    if (e != MX_OK)
        return;
    CHECK((in.mode & 0170000) == (want_dir ? 0040000 : 0100000),
          "%s: type bits %04o", path, in.mode & 0170000);
    CHECK((in.mode & 0007777) == want_perm,
          "%s: mode %04o, want %04o", path, in.mode & 0007777, want_perm);
}

int main(int argc, char *argv[])
{
    static uint8_t staged[65536];
    static uint8_t got[65536];
    static uint8_t pattern[9000];
    static uint8_t back[9000];
    mx_fs_t fs;
    blkctx_t ctx;
    uint16_t ino;
    mx_inode_t in;
    long staged_len;
    int32_t n;
    uint32_t off, i;
    int e, fd;
    FILE *f;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <image-copy> <staged-httpget.bin>\n", argv[0]);
        return 2;
    }

    f = fopen(argv[2], "rb");
    if (!f) { perror(argv[2]); return 2; }
    staged_len = (long)fread(staged, 1, sizeof staged, f);
    fclose(f);
    if (staged_len <= 0 || staged_len >= (long)sizeof staged) {
        fprintf(stderr, "staged httpget size %ld out of range\n", staged_len);
        return 2;
    }

    ctx.fd = open(argv[1], O_RDWR);
    if (ctx.fd < 0) { perror(argv[1]); return 2; }

    e = mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0);
    CHECK(e == MX_OK, "mx_mount_rw on maux-root copy");
    if (e != MX_OK)
        return 1;
    CHECK(fs.s_state == 1, "superblock clean (s_state=1, got %u)", fs.s_state);

    /* Phase-5 landmarks with their contract modes. */
    expect_mode(&fs, "/bin/msh", 0755, 0);
    expect_mode(&fs, "/bin/httpget", 0755, 0);
    expect_mode(&fs, "/etc/rc.conf", 0644, 0);
    expect_mode(&fs, "/etc/passwd", 0644, 0);
    expect_mode(&fs, "/tmp", 0755, 1);
    expect_mode(&fs, "/var/run", 0755, 1);

    /* /bin/httpget byte-exact vs the staged bin (multi-block read). */
    e = mx_lookup(&fs, "/bin/httpget", &ino, &in);
    CHECK(e == MX_OK && (long)in.size == staged_len,
          "/bin/httpget size %lu == staged %ld", (unsigned long)in.size, staged_len);
    off = 0;
    while (e == MX_OK && off < in.size) {
        n = mx_read(&fs, &in, off, got + off, in.size - off);
        if (n <= 0) { e = MX_EIO; break; }
        off += (uint32_t)n;
    }
    CHECK(e == MX_OK && off == in.size && memcmp(got, staged, in.size) == 0,
          "/bin/httpget reads byte-exact (%lu bytes)", (unsigned long)in.size);

    /* Create + write + sync a multi-zone file under /tmp (9 KiB crosses
     * into the single-indirect zone), read it back, unlink, sync clean. */
    for (i = 0; i < sizeof pattern; i++)
        pattern[i] = (uint8_t)(i * 31u + 7u);
    e = mx_create(&fs, "/tmp/wozix-729-smoke", 0644, &ino);
    CHECK(e == MX_OK, "create /tmp/wozix-729-smoke");
    if (e == MX_OK) {
        n = mx_write(&fs, ino, 0, pattern, (uint32_t)sizeof pattern);
        CHECK(n == (int32_t)sizeof pattern, "write %zu bytes (got %ld)",
              sizeof pattern, (long)n);
        CHECK(mx_sync(&fs) == MX_OK, "sync after write");
    }
    e = mx_lookup(&fs, "/tmp/wozix-729-smoke", &ino, &in);
    CHECK(e == MX_OK && in.size == sizeof pattern,
          "smoke file lookup, size %lu", (unsigned long)in.size);
    if (e == MX_OK) {
        n = mx_read(&fs, &in, 0, back, (uint32_t)sizeof back);
        CHECK(n == (int32_t)sizeof back &&
              memcmp(back, pattern, sizeof pattern) == 0,
              "smoke file reads back byte-exact");
    }
    CHECK(mx_unlink(&fs, "/tmp/wozix-729-smoke") == MX_OK, "unlink smoke file");
    CHECK(mx_sync(&fs) == MX_OK, "final sync (clean superblock)");
    CHECK(fs.s_state == 1, "s_state clean after sync (got %u)", fs.s_state);

    fd = ctx.fd;
    close(fd);
    printf("minix-root-host-test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}

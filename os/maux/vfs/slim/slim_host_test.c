/* slim_host_test.c -- HOST/ASan proof for the slim Minix v2 VFS (A2-1113).
 *
 * Usage: slim_host_test <image>   (a mkfs.minix -2 -n 30 image)
 *
 * Mounts RO (empty root), remounts RW with the 1-zone cache, creates a
 * 9,000-byte file pattern (direct zones + single-indirect), reads it back
 * at odd alignment, truncates to 100 B, unlinks a second file, syncs,
 * then remounts RO with a fresh fs and verifies survivors. The caller
 * (scripts/test-slim-vfs.sh) runs fsck.minix -f on the image afterwards.
 * Build with -DMX_CACHE_SLOTS=1 to mirror the 65C02 slim target.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "slim_vfs.h"

static int checks, fails;
#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("ok: " __VA_ARGS__); } \
    else { fails++; printf("FAIL: " __VA_ARGS__); } \
    printf("\n"); \
} while (0)

typedef struct { int fd; } blkctx_t;

static int file_read_blk(void *vctx, uint32_t blk, uint8_t *buf)
{
    blkctx_t *c = vctx;
    ssize_t n = pread(c->fd, buf, MX_BLOCK512, (off_t)blk * MX_BLOCK512);
    return n == (ssize_t)MX_BLOCK512 ? 0 : -1;
}

static int file_write_blk(void *vctx, uint32_t blk, const uint8_t *buf)
{
    blkctx_t *c = vctx;
    ssize_t n = pwrite(c->fd, buf, MX_BLOCK512, (off_t)blk * MX_BLOCK512);
    return n == (ssize_t)MX_BLOCK512 ? 0 : -1;
}

static uint8_t expected(uint32_t i) { return (uint8_t)((i * 31u + (i >> 3)) ^ (i >> 5)); }

int main(int argc, char **argv)
{
    static mx_fs_t fs;
    static mx_inode_t ino_root, inode;
    static mx_dirent_t de;
    static uint8_t wbuf[9000];
    static uint8_t rbuf[9000];
    blkctx_t ctx;
    uint16_t ino = 0;
    uint32_t pos, i, n;
    int rc;

    if (argc != 2) { fprintf(stderr, "usage: %s <image>\n", argv[0]); return 2; }
    ctx.fd = open(argv[1], O_RDWR);
    if (ctx.fd < 0) { perror("open image"); return 2; }

    /* RO mount on the empty mkfs root: "." and ".." only. */
    memset(&fs, 0, sizeof(fs));
    rc = sv_mount_ro(&fs, file_read_blk, &ctx, 0);
    CHECK(rc == MX_OK, "sv_mount_ro rc=%d", rc);
    rc = sv_stat(&fs, "/", &ino, &ino_root);
    CHECK(rc == MX_OK && mx_is_dir(&ino_root), "sv_stat / rc=%d mode=%o", rc, ino_root.mode);
    pos = 0;
    n = 0;
    while (sv_readdir(&fs, &ino_root, &pos, &de) == 1)
        n++;
    CHECK(n == 2, "empty root readdir entries=%u (want 2)", n);

    /* RW: create + write 9,000 B (7 direct zones + single-indirect). */
    memset(&fs, 0, sizeof(fs));
    rc = sv_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, 0);
    CHECK(rc == MX_OK, "sv_mount_rw rc=%d", rc);
    for (i = 0; i < sizeof(wbuf); i++)
        wbuf[i] = expected(i);
    rc = sv_create(&fs, "/hello.txt", 0100644, &ino);
    CHECK(rc == MX_OK, "sv_create /hello.txt rc=%d ino=%u", rc, ino);
    rc = (int)sv_write(&fs, ino, 0, wbuf, sizeof(wbuf));
    CHECK(rc == (int)sizeof(wbuf), "sv_write 9000B rc=%d", rc);

    /* Create then unlink a scratch file (zone + inode must be freed). */
    uint16_t junk = 0;
    rc = sv_create(&fs, "/junk", 0100644, &junk);
    CHECK(rc == MX_OK, "sv_create /junk rc=%d", rc);
    rc = (int)sv_write(&fs, junk, 0, "junkdata", 8);
    CHECK(rc == 8, "sv_write junk rc=%d", rc);

    /* Read back at odd offset/alignment through the 1-zone cache. */
    rc = sv_stat(&fs, "/hello.txt", &ino, &inode);
    CHECK(rc == MX_OK && inode.size == sizeof(wbuf),
          "sv_stat hello rc=%d size=%lu", rc, (unsigned long)inode.size);
    memset(rbuf, 0, sizeof(rbuf));
    int32_t got = sv_read(&fs, &inode, 13, rbuf, sizeof(wbuf) - 13);
    CHECK(got == (int32_t)(sizeof(wbuf) - 13) && memcmp(rbuf, wbuf + 13, sizeof(wbuf) - 13) == 0,
          "sv_read odd-offset match got=%d", (int)got);

    /* Slim bounds: beyond direct+single-indirect must fail MX_EFBIG
       and leave the file untouched (size stays 9000). */
    rc = (int)sv_write(&fs, ino, SLIM_MAX_FILE, "x", 1);
    CHECK(rc == MX_EFBIG, "sv_write at SLIM_MAX_FILE rc=%d (want MX_EFBIG)", rc);
    rc = sv_truncate(&fs, ino, SLIM_MAX_FILE + MX_ZONE_SIZE);
    CHECK(rc == MX_EFBIG, "sv_truncate beyond max rc=%d (want MX_EFBIG)", rc);
    rc = sv_stat(&fs, "/hello.txt", &ino, &inode);
    CHECK(rc == MX_OK && inode.size == sizeof(wbuf),
          "EFBIG attempts left size=%lu (want 9000)", (unsigned long)inode.size);

    /* Truncate, unlink scratch, sync. */
    rc = sv_truncate(&fs, ino, 100);
    CHECK(rc == MX_OK, "sv_truncate ->100 rc=%d", rc);
    rc = sv_unlink(&fs, "/junk");
    CHECK(rc == MX_OK, "sv_unlink /junk rc=%d", rc);
    rc = sv_sync(&fs);
    CHECK(rc == MX_OK, "sv_sync rc=%d", rc);
    close(ctx.fd);

    /* Fresh RO remount: survivors only, truncated size, prefix intact. */
    ctx.fd = open(argv[1], O_RDONLY);
    if (ctx.fd < 0) { perror("reopen"); return 2; }
    memset(&fs, 0, sizeof(fs));
    rc = sv_mount_ro(&fs, file_read_blk, &ctx, 0);
    CHECK(rc == MX_OK, "remount RO rc=%d", rc);
    rc = sv_stat(&fs, "/hello.txt", &ino, &inode);
    CHECK(rc == MX_OK && inode.size == 100,
          "remount stat hello rc=%d size=%lu", rc, (unsigned long)inode.size);
    memset(rbuf, 0, sizeof(rbuf));
    got = sv_read(&fs, &inode, 0, rbuf, 100);
    CHECK(got == 100 && memcmp(rbuf, wbuf, 100) == 0, "remount prefix match got=%d", (int)got);
    rc = sv_stat(&fs, "/junk", &ino, &inode);
    CHECK(rc == MX_ENOENT, "remount /junk gone rc=%d (want MX_ENOENT)", rc);
    rc = sv_stat(&fs, "/", &ino, &ino_root);
    pos = 0; n = 0;
    while (rc == MX_OK && sv_readdir(&fs, &ino_root, &pos, &de) == 1)
        n++;
    CHECK(n == 3, "remount root entries=%u (want . .. hello.txt)", n);

    /* Slim RO ceiling: hand-grow /hello.txt inode past single-indirect
       (size 300000, zone[8] present); trimmed RO read beyond the ceiling
       must fail (<0), not return a hole. Restore bytes for fsck. */
    {
        int fd2 = open(argv[1], O_RDWR);
        uint32_t ioff, orig_size, orig_zone8;
        uint8_t nb[4];
        rc = sv_stat(&fs, "/hello.txt", &ino, &inode);
        ioff = fs.inode_tab_zone * 1024u + (uint32_t)(ino - 1) * MX_INODE_SIZE;
        if (pread(fd2, &orig_size, 4, (off_t)ioff + 8) != 4) return 2;
        if (pread(fd2, &orig_zone8, 4, (off_t)ioff + 56) != 4) return 2;
        nb[0] = 300000u & 0xFF; nb[1] = (300000u >> 8) & 0xFF;
        nb[2] = (300000u >> 16) & 0xFF; nb[3] = (300000u >> 24) & 0xFF;
        if (pwrite(fd2, nb, 4, (off_t)ioff + 8) != 4) return 2;
        nb[0] = fs.s_firstdatazone & 0xFF; nb[1] = (fs.s_firstdatazone >> 8) & 0xFF;
        nb[2] = 0; nb[3] = 0;
        if (pwrite(fd2, nb, 4, (off_t)ioff + 56) != 4) return 2;
        memset(&fs, 0, sizeof(fs));
        rc = sv_mount_ro(&fs, file_read_blk, &ctx, 0);
        CHECK(rc == MX_OK, "ceiling remount rc=%d", rc);
        rc = sv_stat(&fs, "/hello.txt", &ino, &inode);
        got = (rc == MX_OK) ? sv_read(&fs, &inode, 270000, rbuf, 16) : -999;
        CHECK(rc == MX_OK && inode.size == 300000 && got < 0,
              "RO read beyond single-indirect fails: size=%lu got=%d",
              (unsigned long)inode.size, (int)got);
        if (pwrite(fd2, &orig_size, 4, (off_t)ioff + 8) != 4) return 2;
        if (pwrite(fd2, &orig_zone8, 4, (off_t)ioff + 56) != 4) return 2;
        close(fd2);
    }
    close(ctx.fd);

    printf("slim_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}

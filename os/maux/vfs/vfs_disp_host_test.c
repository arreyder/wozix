/* vfs_disp_host_test.c -- end-to-end mailbox test for the Bank-59 VFS ABI
 * (A2-554). Drives a full lifecycle EXCLUSIVELY through the 16-byte wire
 * mailbox, then requires cmd/a2minix fsck, /sbin/fsck.minix -f and
 * cmd/a2minix cat to agree.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I. -o t vfs_disp_host_test.c \
 *       vfs_disp.c minix_rw.c minix_ro.c
 *   ./t <workdir> <a2minix-binary>
 */
#define _POSIX_C_SOURCE 200809L
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "vfs_disp.h"

#define ARENA_LEN (48 * 1024)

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
    return pread(c->fd, buf, 512, (off_t)blk * 512) == 512 ? 0 : -1;
}
static int file_write_blk(void *vctx, uint32_t blk, const uint8_t *buf)
{
    blkctx_t *c = (blkctx_t *)vctx;
    return pwrite(c->fd, buf, 512, (off_t)blk * 512) == 512 ? 0 : -1;
}

static uint8_t arena[ARENA_LEN];
static uint32_t arena_top;

static uint16_t aalloc(uint32_t n)
{
    uint16_t a = (uint16_t)arena_top;
    arena_top += n;
    if (arena_top > ARENA_LEN)
        return 0;
    return a;
}
static uint16_t aput(const char *s)
{
    uint16_t a = aalloc((uint32_t)strlen(s) + 1u);
    if (a)
        strcpy((char *)(arena + a), s);
    return a;
}

static uint16_t mbget16(const mx_mbox_t *m, unsigned off)
{
    return (uint16_t)((uint16_t)m->b[off] | (uint16_t)((uint16_t)m->b[off + 1] << 8));
}
static void mbset16(mx_mbox_t *m, unsigned off, uint16_t v)
{
    m->b[off] = (uint8_t)(v & 0xFFu);
    m->b[off + 1] = (uint8_t)(v >> 8);
}
static uint32_t mbget32(const mx_mbox_t *m, unsigned off)
{
    return (uint32_t)m->b[off] | ((uint32_t)m->b[off + 1] << 8) |
           ((uint32_t)m->b[off + 2] << 16) | ((uint32_t)m->b[off + 3] << 24);
}
static void mbset32(mx_mbox_t *m, unsigned off, uint32_t v)
{
    m->b[off] = (uint8_t)(v & 0xFFu);
    m->b[off + 1] = (uint8_t)((v >> 8) & 0xFFu);
    m->b[off + 2] = (uint8_t)((v >> 16) & 0xFFu);
    m->b[off + 3] = (uint8_t)((v >> 24) & 0xFFu);
}
static void mbox(mx_mbox_t *m, uint8_t op)
{
    memset(m, 0, sizeof *m);
    m->b[MXM_OP] = op;
}

static int run_cmd(const char *fmt, ...)
{
    char buf[1200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return system(buf);
}

int main(int argc, char **argv)
{
    char img[512];
    const char *dir, *a2minix;
    blkctx_t ctx;
    mx_vfs_state_t st;
    mx_mbox_t m;
    uint8_t payload[12 * 1024];
    uint8_t hello[100];
    uint16_t bufaddr, path_big, path_big2, path_hello, path_bin, path_tmp;
    uint16_t ref, ref2;
    uint32_t i;
    int rc;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <workdir> <a2minix-binary>\n", argv[0]);
        return 2;
    }
    dir = argv[1];
    a2minix = argv[2];
    arena_top = 1; /* reserve offset 0 so a failed aput() is distinguishable */
    snprintf(img, sizeof img, "%s/disp.img", dir);

    CHECK(sizeof(mx_mbox_t) == 16, "sizeof(mx_mbox_t) == 16 (%u)", (unsigned)sizeof(mx_mbox_t));

    /* fresh image */
    rc = run_cmd("'%s' mkfs -2 -n 30 -i 352 -z 1024 '%s' >/dev/null 2>&1", a2minix, img);
    CHECK(rc == 0, "a2minix mkfs rc=%d", rc);

    for (i = 0; i < sizeof payload; ++i)
        payload[i] = (uint8_t)((i * 7 + 3) & 0xFF);
    for (i = 0; i < sizeof hello; ++i)
        hello[i] = (uint8_t)('A' + (i % 26));

    path_bin = aput("/bin");
    path_tmp = aput("/tmp");
    path_big = aput("/tmp/big");
    path_big2 = aput("/tmp/big2");
    path_hello = aput("/bin/hello");
    bufaddr = aalloc((uint32_t)sizeof payload);

    ctx.fd = open(img, O_RDWR);
    CHECK(ctx.fd >= 0, "open image rdwr");
    mx_vfs_init(&st);
    mx_vfs_set_transport(&st, file_read_blk, file_write_blk, &ctx);
    st.arena = arena;
    st.arena_len = ARENA_LEN;

    /* MOUNT rw */
    mbox(&m, VFS_MOUNT);
    m.b[MXM_REF] = 1;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_MOUNT rw");

    /* MKDIR /bin, /tmp */
    mbox(&m, VFS_MKDIR); mbset16(&m, MXM_PTR1, path_bin); mbset16(&m, MXM_MODE, 0o755);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget16(&m, MXM_PTR2) != 0, "VFS_MKDIR /bin");
    mbox(&m, VFS_MKDIR); mbset16(&m, MXM_PTR1, path_tmp); mbset16(&m, MXM_MODE, 0o755);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_MKDIR /tmp");

    /* CREATE + OPEN + multi-chunk WRITE 12 KiB (single-indirect) */
    mbox(&m, VFS_CREATE); mbset16(&m, MXM_PTR1, path_big); mbset16(&m, MXM_MODE, 0o644);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_CREATE /tmp/big");
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_big); m.b[MXM_FLAGS] = MX_VFS_WR | MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_OPEN /tmp/big");
    ref = m.b[MXM_REF];
    CHECK(ref >= MX_VFS_FD_BASE && ref <= MX_VFS_FD_MAX, "open refnum %u in 3..34", ref);
    {
        uint32_t off = 0, want;
        int ok = 1, chunks = 0;
        while (off < sizeof payload) {
            uint32_t n = sizeof payload - off < 4096u ? (uint32_t)sizeof payload - off : 4096u;
            memcpy(arena + bufaddr, payload + off, n);
            mbox(&m, VFS_WRITE);
            m.b[MXM_REF] = (uint8_t)ref;
            mbset16(&m, MXM_BUF, bufaddr);
            mbset32(&m, MXM_D0, n);
            if (mx_vfs_dispatch(&st, &m) != 0x00 || mbget32(&m, MXM_D0) != n)
                ok = 0;
            off += n;
            ++chunks;
        }
        want = (uint32_t)sizeof payload;
        CHECK(ok && chunks == 3 && off == want, "VFS_WRITE 12 KiB in %d chunks", chunks);
    }
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_CLOSE after write");

    /* STAT */
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_big);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == sizeof payload,
          "VFS_STAT /tmp/big size=%lu", (unsigned long)mbget32(&m, MXM_D0));

    /* OPEN + SEEK + unaligned READ + full READ */
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_big); m.b[MXM_FLAGS] = MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_OPEN /tmp/big (read)");
    ref = m.b[MXM_REF];
    mbox(&m, VFS_SEEK); m.b[MXM_REF] = (uint8_t)ref; mbset32(&m, MXM_D0, 1000);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_SEEK 1000");
    mbox(&m, VFS_READ); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 37);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == 37 &&
          memcmp(arena + bufaddr, payload + 1000, 37) == 0, "VFS_READ 37 unaligned @1000");
    mbox(&m, VFS_SEEK); m.b[MXM_REF] = (uint8_t)ref; mbset32(&m, MXM_D0, 0);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_SEEK 0");
    mbox(&m, VFS_READ); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, sizeof payload);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == sizeof payload &&
          memcmp(arena + bufaddr, payload, sizeof payload) == 0, "VFS_READ full 12 KiB byte-exact");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_CLOSE after read");

    /* /bin/hello (kept for the final a2minix cat oracle) */
    mbox(&m, VFS_CREATE); mbset16(&m, MXM_PTR1, path_hello); mbset16(&m, MXM_MODE, 0o644);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_CREATE /bin/hello");
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_hello); m.b[MXM_FLAGS] = MX_VFS_WR | MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_OPEN /bin/hello");
    ref = m.b[MXM_REF];
    memcpy(arena + bufaddr, hello, sizeof hello);
    mbox(&m, VFS_WRITE); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, sizeof hello);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == sizeof hello, "VFS_WRITE /bin/hello");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    mx_vfs_dispatch(&st, &m);

    /* TRUNC to 3000 + RENAME big -> big2 */
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_big); m.b[MXM_FLAGS] = MX_VFS_RD | MX_VFS_WR;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_OPEN /tmp/big (rw)");
    ref = m.b[MXM_REF];
    mbox(&m, VFS_TRUNC); m.b[MXM_REF] = (uint8_t)ref; mbset32(&m, MXM_D0, 3000);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_TRUNC 3000");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    mx_vfs_dispatch(&st, &m);
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_big);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == 3000, "VFS_STAT size 3000");
    mbox(&m, VFS_RENAME); mbset16(&m, MXM_PTR1, path_big); mbset16(&m, MXM_PTR2, path_big2);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_RENAME big -> big2");
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_big2);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_STAT renamed big2");

    /* error cases */
    mbox(&m, VFS_READ); m.b[MXM_REF] = 99; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 16);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x43, "bad refnum 99 -> 0x43");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = 1;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x43, "close refnum 1 -> 0x43");
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, aput("/missing")); m.b[MXM_FLAGS] = MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x46, "open missing -> 0x46 ENOENT");
    mbox(&m, VFS_CREATE); mbset16(&m, MXM_PTR1, path_big2); mbset16(&m, MXM_MODE, 0o644);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x47, "create duplicate -> 0x47 EEXIST");
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, aput("/tmp/big2/x")); m.b[MXM_FLAGS] = MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0xEC, "through file -> 0xEC ENOTDIR");
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_tmp); m.b[MXM_FLAGS] = MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "open /tmp dir");
    ref = m.b[MXM_REF];
    mbox(&m, VFS_WRITE); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 8);
    CHECK(mx_vfs_dispatch(&st, &m) == 0xED, "write to dir -> 0xED EISDIR");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    mx_vfs_dispatch(&st, &m);
    mbox(&m, VFS_RMDIR); mbset16(&m, MXM_PTR1, path_tmp);
    CHECK(mx_vfs_dispatch(&st, &m) == 0xEE, "rmdir non-empty /tmp -> 0xEE ENOTEMPTY");

    /* open-file table exhaustion: 32 opens succeed, the 33rd fails 0x48 */
    {
        int opened = 0, ok = 1;
        uint8_t refs[MX_VFS_MAXFDS];
        for (i = 0; i < MX_VFS_MAXFDS; ++i) {
            mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_hello); m.b[MXM_FLAGS] = MX_VFS_RD;
            if (mx_vfs_dispatch(&st, &m) != 0x00) { ok = 0; break; }
            refs[i] = m.b[MXM_REF];
            ++opened;
        }
        CHECK(ok && opened == 32, "opened 32 files (%d)", opened);
        mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_hello); m.b[MXM_FLAGS] = MX_VFS_RD;
        CHECK(mx_vfs_dispatch(&st, &m) == 0x48, "33rd open -> 0x48 table full");
        for (i = 0; i < (uint32_t)opened; ++i) {
            mbox(&m, VFS_CLOSE); m.b[MXM_REF] = refs[i];
            mx_vfs_dispatch(&st, &m);
        }
    }

    /* flush so the read-only mount sees the same on-disk image */
    mbox(&m, VFS_SYNC);
    mx_vfs_dispatch(&st, &m);

    /* EROFS on a read-only mount (separate state) */
    {
        blkctx_t roctx;
        mx_vfs_state_t rost;
        mx_mbox_t rm;
        roctx.fd = open(img, O_RDONLY);
        mx_vfs_init(&rost);
        mx_vfs_set_transport(&rost, file_read_blk, (mx_write_blk512_fn)0, &roctx);
        rost.arena = arena;
        rost.arena_len = ARENA_LEN;
        mbox(&rm, VFS_MOUNT); rm.b[MXM_REF] = 0;
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0x00, "VFS_MOUNT ro");
        mbox(&rm, VFS_CREATE); mbset16(&rm, MXM_PTR1, aput("/nope")); mbset16(&rm, MXM_MODE, 0o644);
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0xEF, "create on ro -> 0xEF EROFS");
        mbox(&rm, VFS_UNLINK); mbset16(&rm, MXM_PTR1, path_hello);
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0xEF, "unlink on ro -> 0xEF EROFS");
        mbox(&rm, VFS_OPEN); mbset16(&rm, MXM_PTR1, path_hello); rm.b[MXM_FLAGS] = MX_VFS_WR;
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0x00, "ro open hello");
        ref2 = rm.b[MXM_REF];
        mbox(&rm, VFS_WRITE); rm.b[MXM_REF] = (uint8_t)ref2; mbset16(&rm, MXM_BUF, bufaddr); mbset32(&rm, MXM_D0, 4);
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0xEF, "write on ro -> 0xEF EROFS");
        close(roctx.fd);
    }

    /* UNLINK big2 + RMDIR /tmp */
    mbox(&m, VFS_UNLINK); mbset16(&m, MXM_PTR1, path_big2);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_UNLINK /tmp/big2");
    mbox(&m, VFS_RMDIR); mbset16(&m, MXM_PTR1, path_tmp);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_RMDIR empty /tmp");

    /* SYNCHRONISE + flush */
    mbox(&m, VFS_SYNC);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_SYNC");
    close(ctx.fd);

    /* external oracles */
    CHECK(run_cmd("'%s' fsck '%s' >/dev/null 2>&1", a2minix, img) == 0, "a2minix fsck clean");
    CHECK(run_cmd("/sbin/fsck.minix -f '%s' >/dev/null 2>&1", img) == 0, "/sbin/fsck.minix -f clean");
    {
        uint8_t got[256];
        FILE *f;
        size_t n;
        char cmd[1200];
        snprintf(cmd, sizeof cmd, "'%s' cat '%s' /bin/hello", a2minix, img);
        f = popen(cmd, "r");
        n = f ? fread(got, 1, sizeof got, f) : 0;
        if (f)
            pclose(f);
        CHECK(n == sizeof hello && memcmp(got, hello, sizeof hello) == 0,
              "a2minix cat /bin/hello byte-exact (%u)", (unsigned)n);
    }

    printf("vfs_disp_host_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails != 0;
}

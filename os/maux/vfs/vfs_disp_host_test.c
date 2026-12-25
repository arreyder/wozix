/* vfs_disp_host_test.c -- end-to-end mailbox test for the Bank-59 VFS ABI
 * (A2-554/A2-557). Drives a full lifecycle through the 16-byte wire mailbox,
 * with all guest access going through the cross-bank copy hooks (Main RAM is
 * modelled as a $0200-$BFFF arena), then requires cmd/a2minix fsck,
 * /sbin/fsck.minix -f and cmd/a2minix cat to agree.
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

/* Guest (Main-RAM) window modelled by the host arena: $0200-$BFFF. */
#define GUEST_LO 0x0200u
#define GUEST_HI 0xBFFFu
#define ARENA_LEN ((uint32_t)(GUEST_HI - GUEST_LO + 1u))
#define GUEST_MBOX 0xBF10u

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
static uint32_t gtop;

static uint16_t galloc(uint32_t n)
{
    uint16_t a = (uint16_t)gtop;
    gtop += n;
    if (gtop > ARENA_LEN)
        return 0;
    return a;
}
static uint16_t gput(const char *s)
{
    uint16_t a = galloc((uint32_t)strlen(s) + 1u);
    if (a)
        strcpy((char *)(arena + (a - GUEST_LO)), s);
    return a;
}

/* Fault injection: bytes of copy allowed before the hook fails. */
static uint32_t fault_in_after = 0xFFFFFFFFu;
static uint32_t fault_out_after = 0xFFFFFFFFu;

static int gaddr_ok(uint16_t a, uint16_t len)
{
    if (len == 0)
        return 1;
    if ((uint32_t)a + len > 0x10000u)   /* 64 KiB wrap */
        return 0;
    if (a < GUEST_LO || (uint32_t)a + len > (uint32_t)GUEST_HI + 1u)
        return 0;                        /* outside $0200-$BFFF */
    return 1;
}
static int a_copy_in(void *ctx, void *dst, uint16_t src, uint16_t len)
{
    (void)ctx;
    if (!gaddr_ok(src, len))
        return -1;
    if ((uint32_t)len > fault_in_after) {
        fault_in_after = 0;
        return -1;
    }
    fault_in_after -= len;
    memcpy(dst, arena + (src - GUEST_LO), len);
    return 0;
}
static int a_copy_out(void *ctx, uint16_t dst, const void *src, uint16_t len)
{
    (void)ctx;
    if (!gaddr_ok(dst, len))
        return -1;
    if ((uint32_t)len > fault_out_after) {
        fault_out_after = 0;
        return -1;
    }
    fault_out_after -= len;
    memcpy(arena + (dst - GUEST_LO), src, len);
    return 0;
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

/* Trampoline simulation: guest mailbox -> local mbox -> dispatch -> guest. */
static uint8_t dispatch_mbox(mx_vfs_state_t *st, uint16_t guest_mbox)
{
    mx_mbox_t m;
    uint8_t r;
    if (st->copy_in(st->copy_ctx, &m, guest_mbox, MX_MBOX_SIZE) != 0)
        return 0x53u;
    r = mx_vfs_dispatch(st, &m);
    (void)st->copy_out(st->copy_ctx, guest_mbox, &m, MX_MBOX_SIZE);
    return r;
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

static void bind(mx_vfs_state_t *st, blkctx_t *ctx)
{
    mx_vfs_init(st);
    mx_vfs_set_transport(st, file_read_blk, file_write_blk, ctx);
    mx_vfs_set_copy(st, a_copy_in, a_copy_out, (void *)0);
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
    uint16_t bufaddr, rdbuf, path_bin, path_tmp, path_big, path_big2, path_hello, path_ftr, path_ftw;
    uint16_t path_aux;
    uint16_t ref;
    uint32_t i;
    int rc;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <workdir> <a2minix-binary>\n", argv[0]);
        return 2;
    }
    dir = argv[1];
    a2minix = argv[2];
    gtop = GUEST_LO + 1; /* reserve $0200 so a failed galloc() is distinguishable */
    snprintf(img, sizeof img, "%s/disp.img", dir);

    CHECK(sizeof(mx_mbox_t) == 16, "sizeof(mx_mbox_t) == 16 (%u)", (unsigned)sizeof(mx_mbox_t));

    rc = run_cmd("'%s' mkfs -2 -n 30 -i 352 -z 1024 '%s' >/dev/null 2>&1", a2minix, img);
    CHECK(rc == 0, "a2minix mkfs rc=%d", rc);

    /* A2-590: one file imported with a ProDOS aux type, so VFS_STAT's gid
     * reply (MXM_BUF) has something non-zero to report. */
    {
        char hostf[512], manifest[512];
        FILE *fp;
        snprintf(hostf, sizeof hostf, "%s/aux.bin", dir);
        fp = fopen(hostf, "wb");
        CHECK(fp != NULL, "write the import fixture");
        if (fp) {
            fwrite("aux-payload", 1, 11, fp);
            fclose(fp);
        }
        snprintf(manifest, sizeof manifest, "%s/aux.manifest", dir);
        fp = fopen(manifest, "w");
        if (fp) {
            fprintf(fp, "%s /aux.bin 0755 $2000\n", hostf);
            fclose(fp);
        }
        rc = run_cmd("'%s' import '%s' '%s' >/dev/null 2>&1", a2minix, manifest, img);
        CHECK(rc == 0, "a2minix import aux $2000 rc=%d", rc);
    }

    for (i = 0; i < sizeof payload; ++i)
        payload[i] = (uint8_t)((i * 7 + 3) & 0xFF);
    for (i = 0; i < sizeof hello; ++i)
        hello[i] = (uint8_t)('A' + (i % 26));

    path_bin = gput("/bin");
    path_tmp = gput("/tmp");
    path_big = gput("/tmp/big");
    path_big2 = gput("/tmp/big2");
    path_hello = gput("/bin/hello");
    path_aux = gput("/aux.bin");
    path_ftr = gput("/tmp/ftr");
    path_ftw = gput("/tmp/ftw");
    bufaddr = galloc((uint32_t)sizeof payload);
    rdbuf = galloc((uint32_t)sizeof payload);
    CHECK(path_bin >= GUEST_LO && bufaddr >= GUEST_LO && rdbuf >= GUEST_LO, "guest addresses allocated");

    ctx.fd = open(img, O_RDWR);
    CHECK(ctx.fd >= 0, "open image rdwr");
    bind(&st, &ctx);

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
        uint32_t off = 0;
        int ok = 1, chunks = 0;
        while (off < sizeof payload) {
            uint32_t n = sizeof payload - off < 4096u ? (uint32_t)sizeof payload - off : 4096u;
            memcpy(arena + (bufaddr - GUEST_LO), payload + off, n);
            mbox(&m, VFS_WRITE);
            m.b[MXM_REF] = (uint8_t)ref;
            mbset16(&m, MXM_BUF, bufaddr);
            mbset32(&m, MXM_D0, n);
            if (mx_vfs_dispatch(&st, &m) != 0x00 || mbget32(&m, MXM_D0) != n)
                ok = 0;
            off += n;
            ++chunks;
        }
        CHECK(ok && chunks == 3 && off == sizeof payload, "VFS_WRITE 12 KiB in %d chunks", chunks);
    }
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_CLOSE after write");

    /* STAT */
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_big);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == sizeof payload,
          "VFS_STAT /tmp/big size=%lu", (unsigned long)mbget32(&m, MXM_D0));

    /* A2-590: STAT returns the inode gid (the ProDOS aux type / load address)
     * in MXM_BUF bytes 4-5; a natively created file keeps gid 0. */
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_aux);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget16(&m, MXM_BUF) == 0x2000,
          "VFS_STAT /aux.bin aux=$%04X (want $2000, gid in MXM_BUF)",
          mbget16(&m, MXM_BUF));
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_big);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget16(&m, MXM_BUF) == 0,
          "VFS_STAT /tmp/big aux=$%04X (native file keeps gid 0)",
          mbget16(&m, MXM_BUF));

    /* OPEN + SEEK + unaligned READ + full READ (spanning staging chunks) */
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_big); m.b[MXM_FLAGS] = MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_OPEN /tmp/big (read)");
    ref = m.b[MXM_REF];
    mbox(&m, VFS_SEEK); m.b[MXM_REF] = (uint8_t)ref; mbset32(&m, MXM_D0, 1000);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_SEEK 1000");
    mbox(&m, VFS_READ); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 37);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == 37 &&
          memcmp(arena + (bufaddr - GUEST_LO), payload + 1000, 37) == 0, "VFS_READ 37 unaligned @1000");
    mbox(&m, VFS_SEEK); m.b[MXM_REF] = (uint8_t)ref; mbset32(&m, MXM_D0, 0);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_SEEK 0");
    mbox(&m, VFS_READ); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, sizeof payload);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == sizeof payload &&
          memcmp(arena + (bufaddr - GUEST_LO), payload, sizeof payload) == 0,
          "VFS_READ full 12 KiB byte-exact (multi-chunk)");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_CLOSE after read");

    /* /bin/hello (kept for the final a2minix cat oracle) */
    mbox(&m, VFS_CREATE); mbset16(&m, MXM_PTR1, path_hello); mbset16(&m, MXM_MODE, 0o644);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_CREATE /bin/hello");
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_hello); m.b[MXM_FLAGS] = MX_VFS_WR | MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "VFS_OPEN /bin/hello");
    ref = m.b[MXM_REF];
    memcpy(arena + (bufaddr - GUEST_LO), hello, sizeof hello);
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

    /* mailbox round-trip through the guest $BF10 area */
    {
        uint16_t gm = GUEST_MBOX;
        mx_mbox_t *gmr = (mx_mbox_t *)(arena + (gm - GUEST_LO));
        mbox(gmr, VFS_STAT);
        mbset16(gmr, MXM_PTR1, path_hello);
        CHECK(dispatch_mbox(&st, gm) == 0x00 && mbget32(gmr, MXM_D0) == sizeof hello,
              "mailbox round-trip (guest $BF10 copy-in/out) size=%lu", (unsigned long)mbget32(gmr, MXM_D0));
    }

    /* error cases */
    mbox(&m, VFS_READ); m.b[MXM_REF] = 99; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 16);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x43, "bad refnum 99 -> 0x43");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = 1;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x43, "close refnum 1 -> 0x43");
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, gput("/missing")); m.b[MXM_FLAGS] = MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x46, "open missing -> 0x46 ENOENT");
    mbox(&m, VFS_CREATE); mbset16(&m, MXM_PTR1, path_big2); mbset16(&m, MXM_MODE, 0o644);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x47, "create duplicate -> 0x47 EEXIST");
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, gput("/tmp/big2/x")); m.b[MXM_FLAGS] = MX_VFS_RD;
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

    /* unbounded-path regression: a 300-byte component with no NUL -> $53 */
    {
        uint16_t p = galloc(300);
        memset(arena + (p - GUEST_LO), 'A', 300);
        mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, p); m.b[MXM_FLAGS] = MX_VFS_RD;
        CHECK(mx_vfs_dispatch(&st, &m) == 0x53, "unterminated 300-byte path -> 0x53");
    }
    /* guest path at $FFF0 (outside $0200-$BFFF / wraps past 0x10000) -> $53 */
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, 0xFFF0u); m.b[MXM_FLAGS] = MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x53, "path at 0xFFF0 -> 0x53");

    /* A2-566 item 1: path fencepost -- 256 chars accepted, 257 rejected */
    {
        uint16_t pa = galloc(258), pb = galloc(258);
        uint32_t k;
        arena[pa - GUEST_LO] = '/';
        for (k = 1; k < 256; ++k)
            arena[(pa - GUEST_LO) + k] = 'a';
        arena[(pa - GUEST_LO) + 256] = 0; /* 256-char path + NUL */
        mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, pa); m.b[MXM_FLAGS] = MX_VFS_RD;
        CHECK(mx_vfs_dispatch(&st, &m) == 0x46, "256-char path accepted (ENOENT $46)");
        arena[pb - GUEST_LO] = '/';
        for (k = 1; k < 257; ++k)
            arena[(pb - GUEST_LO) + k] = 'a';
        arena[(pb - GUEST_LO) + 257] = 0; /* 257-char path: NUL out of range */
        mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, pb); m.b[MXM_FLAGS] = MX_VFS_RD;
        CHECK(mx_vfs_dispatch(&st, &m) == 0x53, "257-char path -> $53");
    }

    /* copy-hook failure mid-READ and mid-WRITE */
    mbox(&m, VFS_CREATE); mbset16(&m, MXM_PTR1, path_ftr); mbset16(&m, MXM_MODE, 0o644);
    mx_vfs_dispatch(&st, &m);
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_ftr); m.b[MXM_FLAGS] = MX_VFS_WR | MX_VFS_RD;
    mx_vfs_dispatch(&st, &m);
    ref = m.b[MXM_REF];
    memcpy(arena + (bufaddr - GUEST_LO), payload, 2048);
    mbox(&m, VFS_WRITE); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 2048);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == 2048, "ftr: write 2048");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    mx_vfs_dispatch(&st, &m);

    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_ftr); m.b[MXM_FLAGS] = MX_VFS_RD;
    mx_vfs_dispatch(&st, &m);
    ref = m.b[MXM_REF];
    fault_out_after = 512; /* first staging chunk succeeds, next fails */
    mbox(&m, VFS_READ); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, rdbuf); mbset32(&m, MXM_D0, 2000);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == 512,
          "fault mid-READ: short count %lu", (unsigned long)mbget32(&m, MXM_D0));
    fault_out_after = 0xFFFFFFFFu;
    mbox(&m, VFS_READ); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 2000);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == 1536 &&
          memcmp(arena + (bufaddr - GUEST_LO), payload + 512, 1536) == 0,
          "fault mid-READ: pos advanced to 512 (next read 1536)");
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    mx_vfs_dispatch(&st, &m);

    mbox(&m, VFS_CREATE); mbset16(&m, MXM_PTR1, path_ftw); mbset16(&m, MXM_MODE, 0o644);
    mx_vfs_dispatch(&st, &m);
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_ftw); m.b[MXM_FLAGS] = MX_VFS_WR | MX_VFS_RD;
    mx_vfs_dispatch(&st, &m);
    ref = m.b[MXM_REF];
    memcpy(arena + (bufaddr - GUEST_LO), payload, 2000);
    fault_in_after = 512;
    mbox(&m, VFS_WRITE); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 2000);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == 512,
          "fault mid-WRITE: short count %lu", (unsigned long)mbget32(&m, MXM_D0));
    fault_in_after = 0xFFFFFFFFu;
    mbox(&m, VFS_CLOSE); m.b[MXM_REF] = (uint8_t)ref;
    mx_vfs_dispatch(&st, &m);
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_ftw);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && mbget32(&m, MXM_D0) == 512,
          "fault mid-WRITE: file size 512 (pos = bytes written)");
    mbox(&m, VFS_UNLINK); mbset16(&m, MXM_PTR1, path_ftr);
    mx_vfs_dispatch(&st, &m);
    mbox(&m, VFS_UNLINK); mbset16(&m, MXM_PTR1, path_ftw);
    mx_vfs_dispatch(&st, &m);

    /* remount clears live fds: old refnums must return $43 */
    mbox(&m, VFS_OPEN); mbset16(&m, MXM_PTR1, path_hello); m.b[MXM_FLAGS] = MX_VFS_RD;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "pre-remount open");
    ref = m.b[MXM_REF];
    mbox(&m, VFS_MOUNT); m.b[MXM_REF] = 1;
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00, "remount rw");
    mbox(&m, VFS_READ); m.b[MXM_REF] = (uint8_t)ref; mbset16(&m, MXM_BUF, bufaddr); mbset32(&m, MXM_D0, 16);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x43, "remount: stale refnum -> 0x43");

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

    /* EROFS on a read-only mount (separate state) */
    {
        blkctx_t roctx;
        mx_vfs_state_t rost;
        mx_mbox_t rm;
        roctx.fd = open(img, O_RDONLY);
        bind(&rost, &roctx);
        mbox(&rm, VFS_MOUNT); rm.b[MXM_REF] = 0;
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0x00, "VFS_MOUNT ro");
        mbox(&rm, VFS_CREATE); mbset16(&rm, MXM_PTR1, gput("/nope")); mbset16(&rm, MXM_MODE, 0o644);
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0xEF, "create on ro -> 0xEF EROFS");
        mbox(&rm, VFS_UNLINK); mbset16(&rm, MXM_PTR1, path_hello);
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0xEF, "unlink on ro -> 0xEF EROFS");
        mbox(&rm, VFS_OPEN); mbset16(&rm, MXM_PTR1, path_hello); rm.b[MXM_FLAGS] = MX_VFS_WR;
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0x00, "ro open hello");
        ref = rm.b[MXM_REF];
        mbox(&rm, VFS_WRITE); rm.b[MXM_REF] = (uint8_t)ref; mbset16(&rm, MXM_BUF, bufaddr); mbset32(&rm, MXM_D0, 4);
        CHECK(mx_vfs_dispatch(&rost, &rm) == 0xEF, "write on ro -> 0xEF EROFS");
        close(roctx.fd);
    }

    /* A2-3705: hosted SYS_XUNLINK leans on these two ops for its type
     * check -- each refuses the other type and the operand survives. */
    mbox(&m, VFS_UNLINK); mbset16(&m, MXM_PTR1, path_tmp);
    CHECK(mx_vfs_dispatch(&st, &m) == 0xED, "VFS_UNLINK on a directory -> 0xED");
    mbox(&m, VFS_RMDIR); mbset16(&m, MXM_PTR1, path_big2);
    CHECK(mx_vfs_dispatch(&st, &m) == 0xEC, "VFS_RMDIR on a file -> 0xEC");
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_tmp);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && m.b[MXM_REF] == 1, "/tmp survives, still a dir");
    mbox(&m, VFS_STAT); mbset16(&m, MXM_PTR1, path_big2);
    CHECK(mx_vfs_dispatch(&st, &m) == 0x00 && m.b[MXM_REF] == 0, "big2 survives, still a file");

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

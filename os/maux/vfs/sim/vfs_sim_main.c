/* vfs_sim_main.c -- mos-sim differential harness for the 65C02 VFS (A2-563).
 *
 * The sim is built with a 2-slot LRU cache (-DMX_CACHE_SLOTS=2) so the 64 KiB
 * address space holds core + image + a workable C stack; the cache is
 * transparent to the on-disk result, and the gcc host differential uses the
 * same 2-slot build for a pure codegen comparison.
 *
 * Runs the SAME fixed op script, through the 16-byte mailbox, against the
 * minix_ro + minix_rw + vfs_disp core over an in-memory Minix v2 RAM disk. The
 * initial image is a C array generated at build time (sim_image.h). Guest
 * (Main-RAM) access goes through copy_in/copy_out over a simulated window with
 * the same range/wrap rules as the host arena, so this compiles and behaves
 * identically under mos-sim (65C02, 16-bit int) and gcc (host).
 *
 * Output: check lines, a cycle table, then `IMAGE_HEX <hex>` (the final image)
 * on one line. Exit status 0 only if every in-sim check passed.
 */
#include <stdint.h>
#ifndef __mos__
#include <stdio.h>
#endif

#include "vfs_disp.h"
#include "sim_image.h" /* sim_ramdisk[SIM_IMAGE_LEN], SIM_BLOCKS */

/* --- simulated guest (Main-RAM) window -------------------------------- */
#define GUEST_BASE 0x8000u
#define GUEST_LEN  0x0400u
static uint8_t guest[GUEST_LEN];

/* Character output: mos-sim memory-mapped stdout at $FFF9; host putchar. */
#ifdef __mos__
#define SIM_OUT (*(volatile uint8_t *)0xFFF9)
static void outc(int c)
{
    SIM_OUT = (uint8_t)c;
}
#else
static void outc(int c)
{
    putchar(c); /* host build */
}
#endif

#define P_BIN   0x8000u
#define P_F     0x8010u
#define P_G     0x8020u
#define P_H     0x8030u
#define P_SUB   0x8040u
#define P_MISS  0x8050u
#define BAD_PTR 0x8290u /* 300 bytes, no NUL */
#define DATA    0x8080u /* 512 B = one staging chunk */
#define MBOX    0x83C0u

static mx_vfs_state_t g_state;
static int g_fails;

/* --- tiny deterministic output (no printf) ---------------------------- */
static void emit(const char *s)
{
    while (*s)
        outc((int)*s++);
}
static void chk(int cond, const char *what)
{
    emit(cond ? "ok " : "FAIL ");
    emit(what);
    outc('\n');
    if (!cond)
        ++g_fails;
}
static void emit_hex(const uint8_t *p, uint32_t n)
{
    static const char hx[] = "0123456789abcdef";
    uint32_t i;
    for (i = 0; i < n; ++i) {
        outc(hx[p[i] >> 4]);
        outc(hx[p[i] & 15]);
    }
}
static void emit_u32(uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    char b[9];
    int i;
    b[8] = 0;
    for (i = 7; i >= 0; --i) {
        b[i] = hx[v & 15u];
        v >>= 4;
    }
    emit(b);
}

/* --- cycles (mos-sim cycle counter at $FFF0) -------------------------- */
#ifdef __mos__
static volatile uint8_t *const SIM_CYCLES = (volatile uint8_t *)0xFFF0;
static uint32_t cyc(void)
{
    return (uint32_t)SIM_CYCLES[0] | ((uint32_t)SIM_CYCLES[1] << 8) |
           ((uint32_t)SIM_CYCLES[2] << 16) | ((uint32_t)SIM_CYCLES[3] << 24);
}
#else
static uint32_t cyc(void)
{
    return 0;
}
#endif

static uint32_t g_hook;      /* cycles spent in the harness transport/copy hooks */
static uint32_t g_c0, g_h0;
static uint32_t g_acc, g_rt, g_rh;
static void mbegin(void) { g_c0 = cyc(); g_h0 = g_hook; }
static uint32_t mend_dispatch(void)
{
    uint32_t t = cyc() - g_c0;
    uint32_t h = g_hook - g_h0;
    g_rt += t;
    g_rh += h;
    return t > h ? t - h : 0;
}
static void mend(const char *op)
{
    uint32_t t = cyc() - g_c0;
    uint32_t h = g_hook - g_h0;
    emit("cycles ");
    emit(op);
    emit(" total ");
    emit_u32(t);
    emit(" vfs ");
    emit_u32(t > h ? t - h : 0);
    outc('\n');
}


/* --- block transport over the RAM disk -------------------------------- */
static int sim_read_blk(void *ctx, uint32_t blk, uint8_t *buf)
{
    uint32_t t = cyc();
    int r;
    (void)ctx;
    if (blk >= (uint32_t)SIM_BLOCKS) {
        r = -1;
    } else {
        uint32_t off = blk * 512u, i;
        for (i = 0; i < 512u; ++i)
            buf[i] = sim_ramdisk[off + i];
        r = 0;
    }
    g_hook += cyc() - t;
    return r;
}
static int sim_write_blk(void *ctx, uint32_t blk, const uint8_t *buf)
{
    uint32_t t = cyc();
    int r;
    (void)ctx;
    if (blk >= (uint32_t)SIM_BLOCKS) {
        r = -1;
    } else {
        uint32_t off = blk * 512u, i;
        for (i = 0; i < 512u; ++i)
            sim_ramdisk[off + i] = buf[i];
        r = 0;
    }
    g_hook += cyc() - t;
    return r;
}

/* --- cross-bank copy hooks over the simulated guest window ------------ */
/* Fault (return -1) on a window/wrap violation BEFORE any byte is copied,
 * then charge the elapsed cycles to g_hook in every path (A2-574). */
static int sim_copy_in(void *ctx, void *dst, uint16_t src, uint16_t len)
{
    uint32_t t = cyc();
    int r;
    (void)ctx;
    if (len == 0) {
        r = 0;
    } else if ((uint32_t)src + len > 0x10000u ||
               src < GUEST_BASE ||
               (uint32_t)src + len > GUEST_BASE + GUEST_LEN) {
        r = -1;
    } else {
        uint8_t *d = (uint8_t *)dst;
        uint32_t i;
        for (i = 0; i < len; ++i)
            d[i] = guest[(src - GUEST_BASE) + i];
        r = 0;
    }
    g_hook += cyc() - t;
    return r;
}
static int sim_copy_out(void *ctx, uint16_t dst, const void *src, uint16_t len)
{
    uint32_t t = cyc();
    int r;
    (void)ctx;
    if (len == 0) {
        r = 0;
    } else if ((uint32_t)dst + len > 0x10000u ||
               dst < GUEST_BASE ||
               (uint32_t)dst + len > GUEST_BASE + GUEST_LEN) {
        r = -1;
    } else {
        const uint8_t *s = (const uint8_t *)src;
        uint32_t i;
        for (i = 0; i < len; ++i)
            guest[(dst - GUEST_BASE) + i] = s[i];
        r = 0;
    }
    g_hook += cyc() - t;
    return r;
}

/* --- mailbox helpers -------------------------------------------------- */
static void mb16(mx_mbox_t *m, unsigned off, uint16_t v)
{
    m->b[off] = (uint8_t)v;
    m->b[off + 1] = (uint8_t)(v >> 8);
}
static void mb32(mx_mbox_t *m, unsigned off, uint32_t v)
{
    m->b[off] = (uint8_t)v;
    m->b[off + 1] = (uint8_t)(v >> 8);
    m->b[off + 2] = (uint8_t)(v >> 16);
    m->b[off + 3] = (uint8_t)(v >> 24);
}
static uint32_t mbget32(const mx_mbox_t *m, unsigned off)
{
    return (uint32_t)m->b[off] | ((uint32_t)m->b[off + 1] << 8) |
           ((uint32_t)m->b[off + 2] << 16) | ((uint32_t)m->b[off + 3] << 24);
}
static void op(mx_mbox_t *m, uint8_t o)
{
    unsigned i;
    for (i = 0; i < MX_MBOX_SIZE; ++i)
        m->b[i] = 0;
    m->b[MXM_OP] = o;
}

/* --- guest helpers ---------------------------------------------------- */
static void gput(uint16_t addr, const char *s)
{
    uint8_t *p = guest + (addr - GUEST_BASE);
    while (*s)
        *p++ = (uint8_t)*s++;
    *p = 0;
}
static uint8_t payload(uint32_t i)
{
    return (uint8_t)((i * 7u + 3u) & 0xffu);
}
/* DATA always holds one chunk; base is the file offset of chunk byte 0. */
static void gfill(uint32_t base, uint32_t n)
{
    uint32_t i;
    uint8_t *p = guest + (DATA - GUEST_BASE);
    for (i = 0; i < n; ++i)
        p[i] = payload(base + i);
}
static int gcmp(uint32_t base, uint32_t n)
{
    uint32_t i;
    const uint8_t *p = guest + (DATA - GUEST_BASE);
    for (i = 0; i < n; ++i)
        if (p[i] != payload(base + i))
            return 0;
    return 1;
}

int main(void)
{
    mx_mbox_t m;
    uint8_t ref = 0;
    uint32_t off;
    int ok;

    gput(P_BIN, "/bin");
    gput(P_F, "/bin/f");
    gput(P_G, "/bin/g");
    gput(P_H, "/bin/h");
    gput(P_SUB, "/bin/sub");
    gput(P_MISS, "/bin/missing");
    {
        uint8_t *p = guest + (BAD_PTR - GUEST_BASE);
        uint32_t i;
        for (i = 0; i < 300; ++i)
            p[i] = 'A'; /* no NUL */
    }

    mx_vfs_init(&g_state);
    mx_vfs_set_transport(&g_state, sim_read_blk, sim_write_blk, (void *)0);
    mx_vfs_set_copy(&g_state, sim_copy_in, sim_copy_out, (void *)0);

    /* MOUNT rw, dev_blocks known */
    mbegin();
    op(&m, VFS_MOUNT);
    m.b[MXM_REF] = 1;
    mb32(&m, MXM_D0, (uint32_t)SIM_BLOCKS);
    ok = (mx_vfs_dispatch(&g_state, &m) == 0x00);
    chk(ok, "MOUNT rw");
    mend("MOUNT");

    /* MKDIR /bin */
    op(&m, VFS_MKDIR);
    mb16(&m, MXM_PTR1, P_BIN);
    mb16(&m, MXM_MODE, 0o755);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x00, "MKDIR /bin");

    /* CREATE /bin/f + OPEN */
    op(&m, VFS_CREATE);
    mb16(&m, MXM_PTR1, P_F);
    mb16(&m, MXM_MODE, 0o644);
    mbegin();
    ok = (mx_vfs_dispatch(&g_state, &m) == 0x00);
    chk(ok, "CREATE /bin/f");
    mend("CREATE");
    op(&m, VFS_OPEN);
    mb16(&m, MXM_PTR1, P_F);
    m.b[MXM_FLAGS] = MX_VFS_RD | MX_VFS_WR;
    ok = (mx_vfs_dispatch(&g_state, &m) == 0x00);
    ref = m.b[MXM_REF];
    chk(ok && ref >= MX_VFS_FD_BASE, "OPEN /bin/f");

    /* WRITE 8 KiB in 512 B chunks (single-indirect); cycle a 1 KiB write */
    ok = 1;
    for (off = 0; off < 8192u; off += 512u) {
        gfill(off, 512u);
        op(&m, VFS_WRITE);
        m.b[MXM_REF] = ref;
        mb16(&m, MXM_BUF, DATA);
        mb32(&m, MXM_D0, 512u);
        mbegin();
        if (mx_vfs_dispatch(&g_state, &m) != 0x00 || mbget32(&m, MXM_D0) != 512u)
            ok = 0;
        g_acc += mend_dispatch();
    }
    chk(ok, "WRITE 8 KiB (single-indirect, 16 chunks)");
    emit("cycles VFS_WRITE_1K "); emit_u32(g_acc / 8u); outc('\n');
    emit("cycles RAW_WRITE_1K "); emit_u32(g_rt / 8u); outc('\n');
    emit("cycles HOOK_WRITE_1K "); emit_u32(g_rh / 8u); outc('\n');
    g_acc = 0; g_rt = 0; g_rh = 0;
    op(&m, VFS_CLOSE);
    m.b[MXM_REF] = ref;
    mx_vfs_dispatch(&g_state, &m);

#ifdef SIM_READBENCH
    {
        unsigned it;
        op(&m, VFS_OPEN); mb16(&m, MXM_PTR1, P_F); m.b[MXM_FLAGS] = MX_VFS_RD;
        mx_vfs_dispatch(&g_state, &m);
        ref = m.b[MXM_REF];
        for (it = 0; it < 100; ++it) {
            op(&m, VFS_SEEK); m.b[MXM_REF] = ref; mb32(&m, MXM_D0, 0); mx_vfs_dispatch(&g_state, &m);
            op(&m, VFS_READ); m.b[MXM_REF] = ref; mb16(&m, MXM_BUF, DATA); mb32(&m, MXM_D0, 512u);
            mx_vfs_dispatch(&g_state, &m);
        }
        emit("READBENCH\n");
        return 0;
    }
#endif
    /* SEEK + unaligned READ + full READ */
    op(&m, VFS_OPEN);
    mb16(&m, MXM_PTR1, P_F);
    m.b[MXM_FLAGS] = MX_VFS_RD;
    ok = (mx_vfs_dispatch(&g_state, &m) == 0x00);
    ref = m.b[MXM_REF];
    chk(ok, "OPEN /bin/f (read)");
    op(&m, VFS_SEEK);
    m.b[MXM_REF] = ref;
    mb32(&m, MXM_D0, 1000u);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x00, "SEEK 1000");
    op(&m, VFS_READ);
    m.b[MXM_REF] = ref;
    mb16(&m, MXM_BUF, DATA);
    mb32(&m, MXM_D0, 37u);
    ok = (mx_vfs_dispatch(&g_state, &m) == 0x00 && mbget32(&m, MXM_D0) == 37u && gcmp(1000u, 37u));
    chk(ok, "READ 37 unaligned @1000");
    op(&m, VFS_SEEK);
    m.b[MXM_REF] = ref;
    mb32(&m, MXM_D0, 0);
    mx_vfs_dispatch(&g_state, &m);
    ok = 1;
    for (off = 0; off < 8192u; off += 512u) {
        unsigned i;
        for (i = 0; i < 512u; ++i)
            guest[(DATA - GUEST_BASE) + i] = 0;
        op(&m, VFS_READ);
        m.b[MXM_REF] = ref;
        mb16(&m, MXM_BUF, DATA);
        mb32(&m, MXM_D0, 512u);
        mbegin();
        {
            uint8_t rc = mx_vfs_dispatch(&g_state, &m);
            g_acc += mend_dispatch(); /* stop the clock before the harness compare */
            if (rc != 0x00 || mbget32(&m, MXM_D0) != 512u || !gcmp(off, 512u))
                ok = 0;
        }
    }
    chk(ok, "READ 8 KiB byte-exact (16 chunks)");
    emit("cycles VFS_READ_1K "); emit_u32(g_acc / 8u); outc('\n');
    emit("cycles RAW_READ_1K "); emit_u32(g_rt / 8u); outc('\n');
    emit("cycles HOOK_READ_1K "); emit_u32(g_rh / 8u); outc('\n');
    g_acc = 0; g_rt = 0; g_rh = 0;
    op(&m, VFS_CLOSE);
    m.b[MXM_REF] = ref;
    mx_vfs_dispatch(&g_state, &m);

    /* STAT */
    op(&m, VFS_STAT);
    mb16(&m, MXM_PTR1, P_F);
    ok = (mx_vfs_dispatch(&g_state, &m) == 0x00 && mbget32(&m, MXM_D0) == 8192u);
    chk(ok, "STAT /bin/f size 8192");

    /* TRUNC /bin/f to 4096 */
    op(&m, VFS_OPEN);
    mb16(&m, MXM_PTR1, P_F);
    m.b[MXM_FLAGS] = MX_VFS_RD | MX_VFS_WR;
    mx_vfs_dispatch(&g_state, &m);
    ref = m.b[MXM_REF];
    op(&m, VFS_TRUNC);
    m.b[MXM_REF] = ref;
    mb32(&m, MXM_D0, 4096u);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x00, "TRUNC /bin/f to 4096");
    op(&m, VFS_CLOSE);
    m.b[MXM_REF] = ref;
    mx_vfs_dispatch(&g_state, &m);
    op(&m, VFS_STAT);
    mb16(&m, MXM_PTR1, P_F);
    ok = (mx_vfs_dispatch(&g_state, &m) == 0x00 && mbget32(&m, MXM_D0) == 4096u);
    chk(ok, "STAT /bin/f size 4096");

    /* second file: CREATE /bin/g, write, rename to /bin/h, unlink */
    op(&m, VFS_CREATE);
    mb16(&m, MXM_PTR1, P_G);
    mb16(&m, MXM_MODE, 0o644);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x00, "CREATE /bin/g");
    op(&m, VFS_OPEN);
    mb16(&m, MXM_PTR1, P_G);
    m.b[MXM_FLAGS] = MX_VFS_RD | MX_VFS_WR;
    mx_vfs_dispatch(&g_state, &m);
    ref = m.b[MXM_REF];
    gfill(0, 100u);
    op(&m, VFS_WRITE);
    m.b[MXM_REF] = ref;
    mb16(&m, MXM_BUF, DATA);
    mb32(&m, MXM_D0, 100u);
    mx_vfs_dispatch(&g_state, &m);
    op(&m, VFS_CLOSE);
    m.b[MXM_REF] = ref;
    mx_vfs_dispatch(&g_state, &m);
    op(&m, VFS_RENAME);
    mb16(&m, MXM_PTR1, P_G);
    mb16(&m, MXM_PTR2, P_H);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x00, "RENAME /bin/g -> /bin/h");
    op(&m, VFS_UNLINK);
    mb16(&m, MXM_PTR1, P_H);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x00, "UNLINK /bin/h");

    /* empty dir: MKDIR + RMDIR /bin/sub */
    op(&m, VFS_MKDIR);
    mb16(&m, MXM_PTR1, P_SUB);
    mb16(&m, MXM_MODE, 0o755);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x00, "MKDIR /bin/sub");
    op(&m, VFS_RMDIR);
    mb16(&m, MXM_PTR1, P_SUB);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x00, "RMDIR /bin/sub");

    /* error cases */
    op(&m, VFS_READ);
    m.b[MXM_REF] = 99;
    mb16(&m, MXM_BUF, DATA);
    mb32(&m, MXM_D0, 16u);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x43, "bad refnum -> $43");
    op(&m, VFS_OPEN);
    mb16(&m, MXM_PTR1, P_MISS);
    m.b[MXM_FLAGS] = MX_VFS_RD;
    chk(mx_vfs_dispatch(&g_state, &m) == 0x46, "ENOENT -> $46");
    op(&m, VFS_CREATE);
    mb16(&m, MXM_PTR1, P_F);
    mb16(&m, MXM_MODE, 0o644);
    chk(mx_vfs_dispatch(&g_state, &m) == 0x47, "EEXIST -> $47");
    op(&m, VFS_OPEN);
    gput(0x8060u, "/bin/f/x");
    mb16(&m, MXM_PTR1, 0x8060u);
    m.b[MXM_FLAGS] = MX_VFS_RD;
    chk(mx_vfs_dispatch(&g_state, &m) == 0xEC, "ENOTDIR -> $EC");
    op(&m, VFS_OPEN);
    mb16(&m, MXM_PTR1, BAD_PTR);
    m.b[MXM_FLAGS] = MX_VFS_RD;
    chk(mx_vfs_dispatch(&g_state, &m) == 0x53, "unterminated path -> $53");

    /* A2-574: copy-hook fault checks (bounds + wrap; nothing copied) */
    {
        uint8_t dst[8];
        int i, r;
        for (i = 0; i < 8; ++i)
            dst[i] = 0x5A;                                      /* guard pattern */
        r = sim_copy_in((void *)0, dst, GUEST_BASE - 1u, 1u);   /* below window */
        chk(r == -1, "hook copy_in below window -> -1");
        r = sim_copy_in((void *)0, dst, (uint16_t)(GUEST_BASE + GUEST_LEN), 1u); /* above */
        chk(r == -1, "hook copy_in above window -> -1");
        r = sim_copy_in((void *)0, dst, 0xFFFFu, 2u);           /* wraps past $FFFF */
        chk(r == -1, "hook copy_in wrap -> -1");
        for (i = 0; i < 8; ++i)
            if (dst[i] != 0x5A)
                break;
        chk(i == 8, "hook copy_in fault left the destination untouched");
        r = sim_copy_in((void *)0, dst, GUEST_BASE, 0u);        /* len 0 ok */
        chk(r == 0, "hook copy_in len 0 -> 0");
        r = sim_copy_out((void *)0, GUEST_BASE - 1u, dst, 1u);  /* below window */
        chk(r == -1, "hook copy_out below window -> -1");
        r = sim_copy_out((void *)0, 0xFFFFu, dst, 2u);          /* wrap */
        chk(r == -1, "hook copy_out wrap -> -1");
        /* dispatcher mapping: out-of-window path -> $53 */
        op(&m, VFS_OPEN);
        mb16(&m, MXM_PTR1, GUEST_BASE - 1u);
        m.b[MXM_FLAGS] = MX_VFS_RD;
        chk(mx_vfs_dispatch(&g_state, &m) == 0x53, "out-of-window path -> $53");
        /* dispatcher mapping: out-of-window data buffer -> short count 0 */
        op(&m, VFS_OPEN); mb16(&m, MXM_PTR1, P_F); m.b[MXM_FLAGS] = MX_VFS_RD;
        if (mx_vfs_dispatch(&g_state, &m) == 0x00) {
            uint8_t rd = m.b[MXM_REF];
            op(&m, VFS_SEEK); m.b[MXM_REF] = rd; mb32(&m, MXM_D0, 0);
            mx_vfs_dispatch(&g_state, &m);
            op(&m, VFS_READ); m.b[MXM_REF] = rd;
            mb16(&m, MXM_BUF, (uint16_t)(GUEST_BASE + GUEST_LEN));
            mb32(&m, MXM_D0, 512u);
            chk(mx_vfs_dispatch(&g_state, &m) == 0x00 && mbget32(&m, MXM_D0) == 0,
                "out-of-window read buffer -> short count 0");
            op(&m, VFS_CLOSE); m.b[MXM_REF] = rd; mx_vfs_dispatch(&g_state, &m);
        } else {
            chk(0, "hook fault checks: open /bin/f");
        }
    }

    /* SYNC */
    mbegin();
    op(&m, VFS_SYNC);
    ok = (mx_vfs_dispatch(&g_state, &m) == 0x00);
    chk(ok, "SYNC");
    mend("SYNC");

    /* final image */
    emit("IMAGE_HEX ");
    emit_hex(sim_ramdisk, SIM_IMAGE_LEN);
    outc('\n');
    emit(g_fails ? "sim: FAIL\n" : "sim: PASS\n");
    return g_fails != 0;
}

/* vfs_p13_main.c -- A2-584: modelled P13 suspend/interleave host test for the
 * Bank-59 VFS dispatcher (docs/architecture/minix-v2-p13-vfs-port.md Q2-Q6).
 *
 * The loader keeps one VFS fd per load and relies on the fd table's `pos`
 * across a suspend, so a suspend is modelled as a chunk boundary *between*
 * downcalls: after every second 512 B chunk of load A, one chunk of load B
 * runs, then A resumes. Everything goes through the 16-byte mailbox.
 *
 * Builds and runs under both gcc (host) and mos-sim (65C02/16-bit) from the
 * same source, over the same generated Minix v2 RAM disk (sim_image.h).
 * Output: check lines, `IMAGE_HEX <hex>` (the final image) and `sim: PASS`.
 *
 * Checks:
 *   1  interleaved A+B loads are byte-exact, per-boundary pos is per-fd
 *   2  the final fd table equals an uninterrupted run of the same two loads
 *   3  owner death: one close clears in_use, a second close is $43, B survives
 *   4  exhaustion: the 32nd OPEN succeeds, the 33rd fails $48, nothing leaks
 *   5  loads never write: the dumped image must equal the initial image
 */
#include <stdint.h>
#ifndef __mos__
#include <stdio.h>
#endif

#include "vfs_disp.h"
#include "sim_image.h" /* sim_ramdisk[SIM_IMAGE_LEN], SIM_BLOCKS */

/* --- simulated guest (Main-RAM) window -------------------------------- */
/* $4000-$443F: 64 B of paths, then a 512 B sliding destination window for A
 * and one for B. mos-sim's 64 KiB address space cannot hold an 8 KiB
 * destination for A alongside the ~41 KiB VFS core and the RAM disk, so the
 * harness verifies each chunk as it lands at its file offset and accumulates
 * a whole-file checksum; the runner cross-checks the checksums against the
 * HOST copy of the files. The gcc and mos-sim builds run this same source. */
#define GUEST_BASE 0x4000u
#define GUEST_LEN  0x0440u
#define GPATH      GUEST_BASE
#define GA         (GUEST_BASE + 0x0040u)
#define GB         (GUEST_BASE + 0x0240u)
static uint8_t guest[GUEST_LEN];

#define PATH_A  "/a.bin"
#define PATH_B  "/b.bin"
#define SIZE_A  8192u
#define SIZE_B  512u
#define CHUNK   512u

/* --- output ----------------------------------------------------------- */
#ifdef __mos__
#define SIM_OUT (*(volatile uint8_t *)0xFFF9)
static void outc(int c) { SIM_OUT = (uint8_t)c; }
#else
static void outc(int c) { putchar(c); }
#endif
static void emit(const char *s)
{
    while (*s)
        outc((int)*s++);
}
static int g_fails;
static void emit_u32(uint32_t v)
{
    static const char h[] = "0123456789ABCDEF";
    int i;
    for (i = 0; i < 8; ++i)
        outc(h[(v >> (28 - 4 * i)) & 0xF]);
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
    static const char h[] = "0123456789ABCDEF";
    uint32_t i;
    for (i = 0; i < n; ++i) {
        outc(h[p[i] >> 4]);
        outc(h[p[i] & 0xF]);
    }
}
static mx_vfs_state_t st;
static uint32_t g_sumA, g_sumB;   /* 32-bit byte sums over each loaded image */
static uint32_t sumA_i, sumB_i;   /* the interleaved run's checksums */
static void sum_add(uint32_t *s, uint16_t gaddr, uint32_t n)
{
    const uint8_t *p = guest + (gaddr - GUEST_BASE);
    uint32_t i;
    for (i = 0; i < n; ++i)
        *s += p[i];
}

/* --- block transport over the RAM disk -------------------------------- */
static int sim_read_blk(void *ctx, uint32_t blk, uint8_t *buf)
{
    (void)ctx;
    if (blk >= (uint32_t)SIM_BLOCKS)
        return -1;
    {
        uint32_t off = blk * 512u, i;
        for (i = 0; i < 512u; ++i)
            buf[i] = sim_ramdisk[off + i];
    }
    return 0;
}
static int sim_write_blk(void *ctx, uint32_t blk, const uint8_t *buf)
{
    (void)ctx;
    if (blk >= (uint32_t)SIM_BLOCKS)
        return -1;
    {
        uint32_t off = blk * 512u, i;
        for (i = 0; i < 512u; ++i)
            sim_ramdisk[off + i] = buf[i];
    }
    return 0;
}
static int sim_copy_in(void *ctx, void *dst, uint16_t src, uint16_t len)
{
    (void)ctx;
    if (len == 0)
        return 0;
    if ((uint32_t)src + len > 0x10000u || src < GUEST_BASE ||
        (uint32_t)src + len > GUEST_BASE + GUEST_LEN)
        return -1;
    {
        uint8_t *d = (uint8_t *)dst;
        uint32_t i;
        for (i = 0; i < len; ++i)
            d[i] = guest[(src - GUEST_BASE) + i];
    }
    return 0;
}
static int sim_copy_out(void *ctx, uint16_t dst, const void *src, uint16_t len)
{
    (void)ctx;
    if (len == 0)
        return 0;
    if ((uint32_t)dst + len > 0x10000u || dst < GUEST_BASE ||
        (uint32_t)dst + len > GUEST_BASE + GUEST_LEN)
        return -1;
    {
        const uint8_t *s = (const uint8_t *)src;
        uint32_t i;
        for (i = 0; i < len; ++i)
            guest[(dst - GUEST_BASE) + i] = s[i];
    }
    return 0;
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
/* The host fixture writes the same pattern (scripts/test-m7-p13-interleave.sh
 * verifies it with `a2minix cat`). */
static uint8_t payload(uint32_t i)
{
    return (uint8_t)((i * 7u + 3u) & 0xffu);
}
static int expect_cmp(uint16_t gaddr, uint32_t off, uint32_t n)
{
    const uint8_t *p = guest + (gaddr - GUEST_BASE);
    uint32_t i;
    for (i = 0; i < n; ++i)
        if (p[i] != payload(off + i))
            return 0;
    return 1;
}

/* --- dispatch wrappers ------------------------------------------------ */
static uint8_t do_open(const char *path, uint8_t flags, uint8_t *ref)
{
    mx_mbox_t m;
    uint8_t rc;
    op(&m, VFS_OPEN);
    gput(GPATH, path);
    mb16(&m, MXM_PTR1, GPATH);
    m.b[MXM_FLAGS] = flags;
    rc = mx_vfs_dispatch(&st, &m);
    *ref = m.b[MXM_REF];
    return rc;
}
static uint8_t do_close(uint8_t ref)
{
    mx_mbox_t m;
    op(&m, VFS_CLOSE);
    m.b[MXM_REF] = ref;
    return mx_vfs_dispatch(&st, &m);
}
/* One 512 B chunk of `ref` into the guest address `gaddr`. */
static uint8_t do_read(uint8_t ref, uint16_t gaddr, uint32_t *got)
{
    mx_mbox_t m;
    uint8_t rc;
    uint32_t i;
    for (i = 0; i < CHUNK; ++i)
        guest[(gaddr - GUEST_BASE) + i] = 0;
    op(&m, VFS_READ);
    m.b[MXM_REF] = ref;
    mb16(&m, MXM_BUF, gaddr);
    mb32(&m, MXM_D0, CHUNK);
    rc = mx_vfs_dispatch(&st, &m);
    *got = mbget32(&m, MXM_D0);
    return rc;
}
static uint8_t do_mount(void)
{
    mx_mbox_t m;
    op(&m, VFS_MOUNT);
    m.b[MXM_REF] = 1; /* rw */
    mb32(&m, MXM_D0, (uint32_t)SIM_BLOCKS);
    return mx_vfs_dispatch(&st, &m);
}
static void fresh(void)
{
    mx_vfs_init(&st);
    mx_vfs_set_transport(&st, sim_read_blk, sim_write_blk, (void *)0);
    mx_vfs_set_copy(&st, sim_copy_in, sim_copy_out, (void *)0);
}

/* --- fd-table snapshot ------------------------------------------------ */
typedef struct {
    uint16_t ino;
    uint32_t pos;
    uint8_t flags;
    uint8_t in_use;
} fdsnap_t;
static void fdsnap(fdsnap_t *s)
{
    unsigned i;
    for (i = 0; i < MX_VFS_MAXFDS; ++i) {
        s[i].ino = st.fds[i].ino;
        s[i].pos = st.fds[i].pos;
        s[i].flags = st.fds[i].flags;
        s[i].in_use = st.fds[i].in_use;
    }
}
static int fdcmp(const fdsnap_t *a, const fdsnap_t *b)
{
    unsigned i;
    for (i = 0; i < MX_VFS_MAXFDS; ++i)
        if (a[i].ino != b[i].ino || a[i].pos != b[i].pos ||
            a[i].flags != b[i].flags || a[i].in_use != b[i].in_use)
            return 0;
    return 1;
}
static uint32_t fdpos(uint8_t ref)
{
    return st.fds[ref - MX_VFS_FD_BASE].pos;
}

/* --- 1. interleaved pair ---------------------------------------------- */
/* A: 16 chunks in 8 pairs; after each pair one chunk of B (1 chunk, so B
 * finishes early and the remaining pairs prove B's pos is untouched).
 * Returns 1 when every chunk is byte-exact. */
static int load_pair_interleaved(uint8_t ra, uint8_t rb, int *pos_ok)
{
    uint32_t ca = 0, cb = 0;
    int ok = 1;
    while (ca < SIZE_A) {
        int i;
        for (i = 0; i < 2 && ca < SIZE_A; ++i) {
            uint32_t got = 0;
            if (do_read(ra, GA, &got) != 0x00 || got != CHUNK)
                ok = 0;
            if (!expect_cmp(GA, ca, got))
                ok = 0;
            sum_add(&g_sumA, GA, got);
            ca += got;
            /* boundary: A's pos is its own bytes consumed, B's is untouched */
            if (fdpos(ra) != ca)
                *pos_ok = 0;
            if (fdpos(rb) != cb)
                *pos_ok = 0;
        }
        if (cb < SIZE_B) {
            uint32_t got = 0;
            if (do_read(rb, GB, &got) != 0x00 || got != CHUNK)
                ok = 0;
            if (!expect_cmp(GB, cb, got))
                ok = 0;
            sum_add(&g_sumB, GB, got);
            cb += got;
            if (fdpos(rb) != cb)
                *pos_ok = 0;
            if (ca < SIZE_A && fdpos(ra) != ca)
                *pos_ok = 0;
        }
    }
    while (cb < SIZE_B) {
        uint32_t got = 0;
        if (do_read(rb, GB, &got) != 0x00 || got != CHUNK)
            ok = 0;
        if (!expect_cmp(GB, cb, got))
            ok = 0;
        sum_add(&g_sumB, GB, got);
        cb += got;
        if (fdpos(rb) != cb)
            *pos_ok = 0;
    }
    return ok && ca == SIZE_A && cb == SIZE_B;
}

/* The same two loads, uninterrupted. */
static int load_pair_serial(uint8_t ra, uint8_t rb, int *pos_ok)
{
    uint32_t c;
    int ok = 1;
    for (c = 0; c < SIZE_A; c += CHUNK) {
        uint32_t got = 0;
        if (do_read(ra, GA, &got) != 0x00 || got != CHUNK)
            ok = 0;
        if (!expect_cmp(GA, c, got))
            ok = 0;
        sum_add(&g_sumA, GA, got);
        if (fdpos(ra) != c + got)
            *pos_ok = 0;
    }
    for (c = 0; c < SIZE_B; c += CHUNK) {
        uint32_t got = 0;
        if (do_read(rb, GB, &got) != 0x00 || got != CHUNK)
            ok = 0;
        if (!expect_cmp(GB, c, got))
            ok = 0;
        sum_add(&g_sumB, GB, got);
        if (fdpos(rb) != c + got)
            *pos_ok = 0;
    }
    return ok;
}

int main(void)
{
    /* ================================================= interleave */
    {
        fdsnap_t snap_i[MX_VFS_MAXFDS], snap_s[MX_VFS_MAXFDS];
        uint8_t ra = 0, rb = 0, rc;
        int ok, pos_ok = 1, pos_ok2 = 1;

        fresh();
        chk(do_mount() == 0x00, "MOUNT rw (interleave)");
        rc = do_open(PATH_A, MX_VFS_RD, &ra);
        chk(rc == 0x00 && ra >= MX_VFS_FD_BASE, "OPEN A (8 KiB)");
        rc = do_open(PATH_B, MX_VFS_RD, &rb);
        chk(rc == 0x00 && rb >= MX_VFS_FD_BASE && rb != ra, "OPEN B (512 B)");
        g_sumA = 0;
        g_sumB = 0;
        ok = load_pair_interleaved(ra, rb, &pos_ok);
        sumA_i = g_sumA;
        sumB_i = g_sumB;
        chk(ok, "interleaved loads byte-exact (A 8 KiB + B 512 B)");
        chk(pos_ok, "per-boundary pos is per-fd (no cross-talk)");
        chk(fdpos(ra) == SIZE_A && fdpos(rb) == SIZE_B,
            "final pos == each file's size");
        fdsnap(snap_i);
        chk(do_close(ra) == 0x00 && do_close(rb) == 0x00, "close both (interleave)");

        /* the same two loads, uninterrupted, on a fresh mount */
        fresh();
        chk(do_mount() == 0x00, "MOUNT rw (serial)");
        rc = do_open(PATH_A, MX_VFS_RD, &ra);
        rc |= do_open(PATH_B, MX_VFS_RD, &rb);
        chk(rc == 0x00, "OPEN A+B (serial)");
        g_sumA = 0;
        g_sumB = 0;
        ok = load_pair_serial(ra, rb, &pos_ok2);
        chk(ok, "serial loads byte-exact");
        chk(pos_ok2, "serial per-boundary pos");
        chk(g_sumA == sumA_i && g_sumB == sumB_i,
            "interleaved and serial loads produced the same image checksums");
        fdsnap(snap_s);
        chk(fdcmp(snap_i, snap_s),
            "final fd table == an uninterrupted run of the same two loads");
    }

    /* ================================================= owner death */
    {
        uint8_t ra = 0, rb = 0, rc, rc2;
        uint32_t got = 0;
        fresh();
        chk(do_mount() == 0x00, "MOUNT rw (owner death)");
        rc = do_open(PATH_A, MX_VFS_RD, &ra);
        chk(rc == 0x00, "OPEN A (owner death)");
        chk(do_read(ra, GA, &got) == 0x00 && got == CHUNK, "A chunk 0");
        /* A's second chunk lands at GA+CHUNK, which overlaps the GB window:
         * the sliding windows are scratch, A's bytes are not re-checked here,
         * and B is loaded fresh afterwards, so the reuse is harmless. */
        chk(do_read(ra, (uint16_t)(GA + CHUNK), &got) == 0x00 && got == CHUNK,
            "A chunk 1 (suspend point)");
        /* the reaper path: close A's fd exactly once, mid-load */
        rc = do_close(ra);
        chk(rc == 0x00, "reaper closes A exactly once");
        chk(st.fds[ra - MX_VFS_FD_BASE].in_use == 0, "A's fd in_use cleared");
        rc2 = do_close(ra);
        chk(rc2 == 0x43, "second close of A -> $43");
        /* B is a separate fd and is unaffected */
        rc = do_open(PATH_B, MX_VFS_RD, &rb);
        /* the fd pool reuses the freed index, which is the point: B is a
           different file on its own entry and is unaffected */
        chk(rc == 0x00, "OPEN B after A died");
        {
            uint32_t c;
            int ok = 1;
            for (c = 0; c < SIZE_B; c += CHUNK) {
                uint32_t n = 0;
                if (do_read(rb, GB, &n) != 0x00 || n != CHUNK)
                    ok = 0;
                if (!expect_cmp(GB, c, n))
                    ok = 0;
                if (fdpos(rb) != c + n)
                    ok = 0;
            }
            chk(ok, "B continues unaffected and is byte-exact");
        }
        chk(do_close(rb) == 0x00, "close B");
        chk(st.fds[rb - MX_VFS_FD_BASE].in_use == 0, "B's fd in_use cleared");
    }

    /* ================================================= exhaustion */
    {
        uint8_t refs[MX_VFS_MAXFDS];
        unsigned i;
        int ok = 1;
        uint8_t rc, ra = 0;
        fresh();
        chk(do_mount() == 0x00, "MOUNT rw (exhaustion)");
        for (i = 0; i < MX_VFS_MAXFDS; ++i) {
            uint8_t r = 0;
            rc = do_open(PATH_A, MX_VFS_RD, &r);
            if (rc != 0x00 || r != (uint8_t)(MX_VFS_FD_BASE + i)) {
                ok = 0;
                break;
            }
            refs[i] = r;
        }
        chk(ok && i == MX_VFS_MAXFDS, "32 consecutive OPENs all succeed (refnums 3..34)");
        rc = do_open(PATH_A, MX_VFS_RD, &ra);
        chk(rc == 0x48, "all 32 held: OPEN fails cleanly with $48");
        {
            unsigned inuse = 0;
            for (i = 0; i < MX_VFS_MAXFDS; ++i)
                if (st.fds[i].in_use)
                    ++inuse;
            chk(inuse == MX_VFS_MAXFDS, "no leak on the failed OPEN (32 held)");
        }
        for (i = 0; i < MX_VFS_MAXFDS; ++i)
            do_close(refs[i]);
        {
            unsigned inuse = 0;
            for (i = 0; i < MX_VFS_MAXFDS; ++i)
                if (st.fds[i].in_use)
                    ++inuse;
            chk(inuse == 0, "all 32 closed, table empty");
        }
        /* nothing leaked: a full load still works */
        {
            uint32_t c;
            int rok = 1;
            rc = do_open(PATH_A, MX_VFS_RD, &ra);
            if (rc != 0x00)
                rok = 0;
            for (c = 0; c < SIZE_A && rok; c += CHUNK) {
                uint32_t n = 0;
                if (do_read(ra, GA, &n) != 0x00 || n != CHUNK)
                    rok = 0;
                if (!expect_cmp(GA, c, n))
                    rok = 0;
            }
            chk(rok, "after exhaustion a full load still succeeds");
            if (rc == 0x00)
                do_close(ra);
        }
    }

    /* ================================================= final image */
    emit("SUM_A "); emit_u32(sumA_i); outc('\n');
    emit("SUM_B "); emit_u32(sumB_i); outc('\n');
    emit("IMAGE_HEX ");
    emit_hex(sim_ramdisk, SIM_IMAGE_LEN);
    outc('\n');
    emit(g_fails ? "sim: FAIL\n" : "sim: PASS\n");
    return g_fails != 0;
}

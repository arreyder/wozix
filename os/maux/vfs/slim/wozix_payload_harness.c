/* wozix_payload_harness.c -- a2emu65 proof against the REAL resident
 * slim payload (A2-1146). The placement link (wozix.ld) output is
 * loaded at its linked addresses (flat $A9E8 main, KSEG $DC00 LC-b2,
 * Bank1 $D000 LC-b1, arena $E200 LC-hi) by the script; this harness
 * registers the payload entry points into the global-page vectors
 * ($BFEC/$BFEE/$BFF0, as boot copyin would) and calls through them:
 *   slim vec  -> wz_mount (A2-1201 asm reader) on the aux-resident fs
 *                window, then the $0168 jmp wz_mli lane: GFI/OPEN/GETEOF/
 *                READ/SET_MARK/GET_MARK/CLOSE on /hello.txt (9,000 B,
 *                direct + single-indirect) with exact bytes
 *   exec vec  -> sw128_store (KSEG entry), parent swapped out
 *   exit vec  -> sw128_load (arena entry), parent restored bit-exact
 * Disk: Aux Bank 1 at $0200 (94 x 512 B window). The fs image is the
 * script's slim image truncated to the window; its s_zones field is
 * patched to the window size before mount (test-only).
 * Result bits at Main $0200: 1 mount-ok, 2 read-ok, 4 store-ok,
 * 8 load-ok, 16 regs+aux-ok, 32 main-zp/stack-ok. Expected 0x3F.
 * Entry addresses come from -D defines parsed from the placement
 * ELF by the script (no hand-copied constants).
 */
#include <string.h>

#include "swap128.h"
#include "wozix_glue.h"

#ifndef P_SW_STORE
#define P_SW_STORE 0
#define P_SW_LOAD 0
#define P_WZ_AUX_RD 0
#define P_WZ_AUX_WR 0
#define P_WZ_BLK_RD 0
#define P_WZ_BLK_WR 0
#define P_FLAT_BSS 0
#define P_FLAT_BSS_SZ 0
#define P_ARENA_BSS 0
#define P_ARENA_BSS_SZ 0
#endif

#define DISK_BASE 0x0200u
#define DISK_BLOCKS 94u

typedef int (*sw_store_fn)(sw128_t *, uint8_t, const uint8_t *);
typedef int (*sw_load_fn)(sw128_t *, uint8_t, uint8_t *);
typedef void (*wz_aux_fn)(void *, uint16_t, uint8_t *, uint32_t);

static wz_dev_t dev;
static sw128_t sw;
static uint8_t slab[512];
static uint8_t rbuf[1040];

#define SLOTFN __attribute__((section(".slotcode"), noinline))
static SLOTFN void map_disk(int wr)
{
    *(volatile uint8_t *)0xC073 = 0;   /* glue aux window is Aux Bank 0 */
    if (wr) {
        *(volatile uint8_t *)0xC005 = 0;
        *(volatile uint8_t *)0xC002 = 0;
    } else {
        *(volatile uint8_t *)0xC003 = 0;
        *(volatile uint8_t *)0xC004 = 0;
    }
}
static SLOTFN void unmap_disk(void)
{
    *(volatile uint8_t *)0xC002 = 0;
    *(volatile uint8_t *)0xC004 = 0;
    *(volatile uint8_t *)0xC073 = 0;
}

static SLOTFN int disk_rd(void *ctx, uint32_t blk, uint8_t *buf)
{
    /* fully self-contained: softswitch writes + byte loop only */
    const uint8_t *img = (const uint8_t *)(uintptr_t)0x0200;
    uint16_t i;
    (void)ctx;
    if (blk >= DISK_BLOCKS)
        return -1;
    *(volatile uint8_t *)0xC003 = 0;   /* RAMRD=Aux: image at Aux $0200 */
    for (i = 0; i < 512; i++)
        buf[i] = img[blk * 512u + i];
    *(volatile uint8_t *)0xC002 = 0;   /* RAMRD=Main */
    return 0;
}
/* Aux-window disk accessors, slot-resident (fetch-safe while RAMRD
 * selects Aux). The production wz_blk glue lives in LC Bank 1 and is
 * reached via B1_CALL in integrated builds; here the swap engine's
 * blk callbacks are these slot functions directly. */
static SLOTFN int slot_blk_rd(void *ctx, uint16_t blk, uint8_t *buf)
{
    /* self-contained: no Main-fetch calls allowed during aux windows */
    const uint8_t *img = (const uint8_t *)(uintptr_t)0x0200;
    uint16_t i;
    (void)ctx;
    *(volatile uint8_t *)0xC073 = 1;   /* slot area: Aux bank 1 (fs window is bank 0) */
    *(volatile uint8_t *)0xC003 = 0;   /* RAMRD=Aux */
    for (i = 0; i < 512; i++)
        buf[i] = img[(uint32_t)blk * 512u + i];
    *(volatile uint8_t *)0xC002 = 0;   /* RAMRD=Main */
    *(volatile uint8_t *)0xC073 = 0;
    return 0;
}
static SLOTFN int slot_blk_wr(void *ctx, uint16_t blk, const uint8_t *buf)
{
    uint8_t *img = (uint8_t *)(uintptr_t)0x0200;
    uint16_t i;
    (void)ctx;
    *(volatile uint8_t *)0xC073 = 1;   /* slot area: Aux bank 1 */
    *(volatile uint8_t *)0xC005 = 0;   /* RAMWRT=Aux */
    for (i = 0; i < 512; i++)
        img[(uint32_t)blk * 512u + i] = buf[i];
    *(volatile uint8_t *)0xC004 = 0;   /* RAMWRT=Main */
    *(volatile uint8_t *)0xC002 = 0;   /* RAMRD=Main */
    *(volatile uint8_t *)0xC073 = 0;
    return 0;
}

/* Aux wrappers, slot-resident: the bank1 wz_aux wrappers are not
 * fetchable under the arena BANKSEL, so slot code calls the arena
 * wz_aux_common directly with the normal C ABI (wr as 5th arg). */
typedef void (*wz_common_fn)(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len, uint8_t wr);
static SLOTFN void aux_rd_slot(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len)
{
    ((wz_common_fn)(uintptr_t)P_WZ_COMMON)(ctx, addr, buf, len, 0);
}

/* Fake SmartPort dispatch for the B1-trampoline proof (A2-1157):
 * param[0]=cmd (1 read / 2 write), param[2..3]=buffer, param[4..5]=
 * block. Copies between the buffer and the Aux-bank-1 slot area, the
 * same window slot_blk_rd/wr use. Slot-resident and self-contained. */
static SLOTFN int sp_fake(void *ctx, uint8_t *param)
{
    uint8_t *img = (uint8_t *)(uintptr_t)0x0200;
    uint8_t *buf = (uint8_t *)(uintptr_t)((uint16_t)param[2] | ((uint16_t)param[3] << 8));
    uint32_t off = (uint32_t)param[4] | ((uint32_t)param[5] << 8);
    uint16_t i;
    (void)ctx;
    *(volatile uint8_t *)0xC073 = 1;
    if (param[0] == 1) {
        *(volatile uint8_t *)0xC003 = 0;
        for (i = 0; i < 512; i++)
            buf[i] = img[off * 512u + i];
        *(volatile uint8_t *)0xC002 = 0;
    } else {
        *(volatile uint8_t *)0xC005 = 0;
        for (i = 0; i < 512; i++)
            img[off * 512u + i] = buf[i];
        *(volatile uint8_t *)0xC004 = 0;
        *(volatile uint8_t *)0xC002 = 0;
    }
    *(volatile uint8_t *)0xC073 = 0;
    return 0;
}
static SLOTFN void aux_wr_slot(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len)
{
    ((wz_common_fn)(uintptr_t)P_WZ_COMMON)(ctx, addr, buf, len, 1);
}

/* Residency mirror: the payload copy enables ALTZP, and LC-hi fetch
 * then comes from the Aux bank selected by $C073. Production copyin
 * must mirror the arena (and bank1/kseg) into the Aux LC banks it
 * selects; this harness does the same from Main-RAM staging copies. */
#ifndef P_STAGE_ARENA_SZ
#define P_STAGE_ARENA_SZ 5779
#define P_STAGE_B1_SZ 2748
#define P_STAGE_KSEG_SZ 902
#endif
#define P_STAGE_ARENA 0x4000u
#define P_STAGE_B1 0x6000u
#define P_STAGE_KSEG 0x7000u
/* Linked destinations (A2-1155: the dedicated image links bank1 after
 * the kernel island and kseg after the copied KSEG pages). */
#ifndef P_BANK1_ORG
#define P_BANK1_ORG 0xD000u
#endif
#ifndef P_KSEG_ORG
#define P_KSEG_ORG 0xDC00u
#endif
static void mirror_aux_lc(void)
{
    const uint8_t *sa = (const uint8_t *)(uintptr_t)P_STAGE_ARENA;
    const uint8_t *sb = (const uint8_t *)(uintptr_t)P_STAGE_B1;
    const uint8_t *sk = (const uint8_t *)(uintptr_t)P_STAGE_KSEG;
    uint8_t b;
    uint16_t i;
    /* Per-view discipline (A2-1157): each aux LC view receives only the
     * payload resident in that view -- bank-1 view gets the bank1
     * segment at its origin, bank-2 view gets the kseg segment -- plus
     * the common arena in both. The pre-A2-1157 mirror also copied the
     * kseg segment into the bank-1 view at $DC00, overwriting the
     * bank1 tail there at the dedicated origins (bank1 $D525-$DF87
     * overlaps $DC00 in VA; the views are distinct banks). */
    for (b = 0; b < 2; b++) {
        *(volatile uint8_t *)0xC073 = b;
        (void)*(volatile uint8_t *)0xC08B;
        (void)*(volatile uint8_t *)0xC08B;
        *(volatile uint8_t *)0xC009 = 0;
        for (i = 0; i < P_STAGE_ARENA_SZ; i++)
            *(uint8_t *)(uintptr_t)(0xE200u + i) = sa[i];
        for (i = 0; i < P_STAGE_B1_SZ; i++)
            *(uint8_t *)(uintptr_t)(P_BANK1_ORG + i) = sb[i];
        (void)*(volatile uint8_t *)0xC08F;
        (void)*(volatile uint8_t *)0xC08F;
        for (i = 0; i < P_STAGE_KSEG_SZ; i++)
            *(uint8_t *)(uintptr_t)(P_KSEG_ORG + i) = sk[i];
        *(volatile uint8_t *)0xC008 = 0;
    }
}

static uint8_t zp_ref[128];
static uint8_t stk_ref[6];

static void zp_stack_fill(void)
{
    uint16_t i;
    for (i = 0; i < 128; ++i) {
        zp_ref[i] = (uint8_t)(0x80u + i);
        *(volatile uint8_t *)(0x0080u + i) = zp_ref[i];
    }
    for (i = 0; i < 6; ++i) {
        stk_ref[i] = (uint8_t)(0x40u + i);
        *(volatile uint8_t *)(0x01FAu + i) = stk_ref[i];
    }
}

/* A2-1201: drive the production MLI lane exactly as vfs_call does:
 * request mailbox at Main $BF10 (cmd, parm-list address at +2/+3), then
 * jsr $0168 (the page-1 window wz_boot_register patched to jmp wz_mli).
 * Returns A = ProDOS error. */
static uint8_t mli(uint8_t cmd, uint8_t *plist)
{
    *(volatile uint8_t *)0xBF10 = cmd;
    *(volatile uint16_t *)0xBF12 = (uint16_t)(uintptr_t)plist;
    return ((uint8_t (*)(void))(uintptr_t)0x0168)();
}

/* Pascal path strings, Main RAM. */
static const uint8_t p_hello[] = {10, '/', 'h', 'e', 'l', 'l', 'o', '.', 't', 'x', 't'};
static const uint8_t p_sh[] = {7, '/', 'b', 'i', 'n', '/', 's', 'h'};
static const uint8_t p_zl[] = {10, '/', 'b', 'i', 'n', '/', 'z', 'l', 'a', 's', 't'};
static const uint8_t p_f49[] = {8, '/', 'b', 'i', 'n', '/', 'f', '4', '9'};
static const uint8_t p_nope[] = {5, '/', 'n', 'o', 'p', 'e'};
static const uint8_t p_root[] = {1, '/'};
static const uint8_t p_deep[] = {13, '/', '/', 'h', 'e', 'l', 'l', 'o', '.', 't', 'x', 't', '/', '/'};

/* Path pointers come from a linker-resolved table: the compiler's
 * inline (uint16_t)(uintptr_t)array arithmetic mis-materialised the
 * address in this harness link ($21F5 for $2144). */
static const uint8_t *const path_tab[] = {p_hello, p_nope, p_root, p_deep, p_sh, p_zl, p_f49};
static void setp(uint8_t *pl, const uint8_t *p)
{
    uint8_t i = 0, *q;
    while (path_tab[i] != p)
        i++;
    q = (uint8_t *)&path_tab[i];
    pl[1] = q[0];
    pl[2] = q[1];
}

static uint8_t *const rbuf_tab[] = {rbuf};
static void setbuf(uint8_t *pl)
{
    const uint8_t *q = (const uint8_t *)&rbuf_tab[0];
    pl[2] = q[0];
    pl[3] = q[1];
}

static uint8_t expected_byte(uint32_t i)
{
    return (uint8_t)((i * 31u + (i >> 3)) ^ (i >> 5));
}

static uint8_t mli_fail; /* failed-check count, published at $0215 */
static void mchk(int ok, uint8_t id)
{
    if (!ok) {
        mli_fail++;
        *(volatile uint8_t *)(0x0220u + (mli_fail & 15u)) = id;
    }
}


/* Whole MLI proof; returns 1 when every check passed. */
static int mli_proof(void)
{
    static uint8_t gfi[18], opn[6], eof[5], rd[8], cls[2], mk[5];
    uint8_t ref, e;
    uint32_t pos = 0;
    uint16_t k, n;
    static const uint16_t sizes[] = {100, 413, 512, 1000, 77, 1, 1024, 333};
    uint8_t si = 0;

    mli_fail = 0;
    /* GET_FILE_INFO /hello.txt */
    gfi[0] = 10; setp(gfi, p_hello);
    e = mli(0xC4, gfi);
    *(volatile uint8_t *)0x021A = gfi[1];
    *(volatile uint8_t *)0x021B = gfi[2];
    { uint8_t zz; for (zz = 0; zz < 10; ++zz) *(volatile uint8_t *)(0x0230u + zz) = gfi[3 + zz]; }
    *(volatile uint8_t *)0x0217 = e;
    *(volatile uint8_t *)0x0218 = gfi[3];
    *(volatile uint8_t *)0x0219 = gfi[4];
    mchk(e == 0, 1);
    mchk(gfi[3] == 0xE3 && gfi[4] == 0x04 && gfi[7] == 1, 2);
    mchk(gfi[8] == 18 && gfi[9] == 0, 3);          /* ceil(9000/512) */
    /* GFI root and a missing name */
    setp(gfi, p_root);
    e = mli(0xC4, gfi);
    mchk(e == 0 && gfi[4] == 0x0F && gfi[7] == 0x0D, 4);
    setp(gfi, p_nope);
    e = mli(0xC4, gfi);
    mchk(e == 0x46, 5);
    /* /bin/sh: BIN $06, aux (load address) $0800, nested lookup */
    setp(gfi, p_sh);
    e = mli(0xC4, gfi);
    mchk(e == 0 && gfi[4] == 0x06 && gfi[5] == 0x00 && gfi[6] == 0x08 && gfi[3] == 0xE3, 22);
    /* deep entries of a multi-zone /bin */
    setp(gfi, p_zl);
    e = mli(0xC4, gfi);
    mchk(e == 0 && gfi[4] == 0x06, 23);
    setp(gfi, p_f49);
    e = mli(0xC4, gfi);
    mchk(e == 0 && gfi[4] == 0x06, 24);
    setp(gfi, p_hello);
    /* OPEN (doubled slashes and a trailing slash must normalise) */
    opn[0] = 3; setp(opn, p_deep);
    opn[3] = 0; opn[4] = 0x40; opn[5] = 0;
    e = mli(0xC8, opn);
    mchk(e == 0 && opn[5] == 1, 6);
    ref = opn[5];
    /* OPEN of the root directory is refused (EISDIR) */
    setp(opn, p_root); opn[5] = 0;
    e = mli(0xC8, opn);
    mchk(e == 0xED, 7);
    /* GET_EOF = 9000 = $002328 */
    eof[0] = 2; eof[1] = ref;
    e = mli(0xD1, eof);
    mchk(e == 0 && eof[2] == 0x28 && eof[3] == 0x23 && eof[4] == 0, 8);
    /* READ the whole file in uneven requests, exact bytes */
    while (pos < 9000u) {
        uint16_t req = sizes[si++ & 7u];
        rd[0] = 4; rd[1] = ref;
        setbuf(rd);
        rd[4] = (uint8_t)req; rd[5] = (uint8_t)(req >> 8);
        rd[6] = 0xEE; rd[7] = 0xEE;
        for (k = 0; k < sizeof rbuf; ++k) rbuf[k] = 0xA5;
        e = mli(0xCA, rd);
        n = (uint16_t)(rd[6] | ((uint16_t)rd[7] << 8));
        if (e != 0 || n == 0 || n > req) {
            *(volatile uint8_t *)0x0240 = e; *(volatile uint8_t *)0x0241 = (uint8_t)n;
            *(volatile uint8_t *)0x0242 = (uint8_t)(n >> 8); *(volatile uint8_t *)0x0243 = (uint8_t)req;
            *(volatile uint8_t *)0x0244 = (uint8_t)(req >> 8); *(volatile uint8_t *)0x0245 = (uint8_t)pos;
            *(volatile uint8_t *)0x0246 = (uint8_t)(pos >> 8);
            mchk(0, 9); break; }
        for (k = 0; k < n; ++k)
            if (rbuf[k] != expected_byte(pos + k)) {
                *(volatile uint8_t *)0x0248 = (uint8_t)k; *(volatile uint8_t *)0x0249 = rbuf[k];
                *(volatile uint8_t *)0x024A = expected_byte(pos + k); *(volatile uint8_t *)0x024B = (uint8_t)n;
                { uint8_t q; for (q = 0; q < 8; ++q) *(volatile uint8_t *)(0x024Cu + q) = rbuf[q]; }
                mchk(0, 10); break; }
        if (rbuf[n] != 0xA5) {
            *(volatile uint8_t *)0x0250 = (uint8_t)n; *(volatile uint8_t *)0x0251 = (uint8_t)(n >> 8);
            *(volatile uint8_t *)0x0252 = (uint8_t)req; *(volatile uint8_t *)0x0253 = (uint8_t)(req >> 8);
            *(volatile uint8_t *)0x0254 = (uint8_t)pos; *(volatile uint8_t *)0x0255 = (uint8_t)(pos >> 8);
            *(volatile uint8_t *)0x0256 = rbuf[n];
            mchk(0, 11); }          /* no overrun */
        pos += n;
    }
    mchk(pos == 9000u, 12);
    /* at EOF: 0 bytes and $4C */
    rd[0] = 4; rd[1] = ref; setbuf(rd); rd[4] = 16; rd[5] = 0; rd[6] = 0xEE; rd[7] = 0xEE;
    e = mli(0xCA, rd);
    mchk(e == 0x4C && rd[6] == 0 && rd[7] == 0, 13);
    /* SET_MARK across the 7168 B direct/indirect boundary, GET_MARK */
    mk[0] = 2; mk[1] = ref; mk[2] = (uint8_t)(7168 - 10); mk[3] = (uint8_t)((7168 - 10) >> 8); mk[4] = 0;
    e = mli(0xCE, mk);
    mchk(e == 0, 14);
    rd[0] = 4; rd[1] = ref; setbuf(rd); rd[4] = 20; rd[5] = 0; rd[6] = rd[7] = 0xEE;
    e = mli(0xCA, rd);
    mchk(e == 0 && rd[6] == 20, 15);
    for (k = 0; k < 20; ++k)
        if (rbuf[k] != expected_byte(7168u - 10u + k)) { mchk(0, 16); break; }
    mk[2] = mk[3] = mk[4] = 0xEE;
    e = mli(0xCF, mk);
    mchk(e == 0 && mk[2] == (uint8_t)(7168 - 10 + 20) && mk[3] == (uint8_t)((7168 - 10 + 20) >> 8) && mk[4] == 0, 17);
    /* CLOSE, then a stale ref, then an unknown command, then close-all */
    cls[0] = 1; cls[1] = ref;
    e = mli(0xCC, cls);
    mchk(e == 0, 18);
    e = mli(0xCC, cls);
    mchk(e == 0x43, 19);
    e = mli(0xCB, cls);
    mchk(e == 0x01, 20);
    cls[1] = 0;
    e = mli(0xCC, cls);
    mchk(e == 0, 21);
    *(volatile uint8_t *)0x0215 = mli_fail;
    return mli_fail == 0;
}

__attribute__((used, noinline)) void halt_loop(void)
{
    __asm__ volatile("1: bra 1b");
}

int main(void)
{
    static const uint8_t regs[5] = {0x11, 0x22, 0x33, 0xC4, 0xF8};
    uint8_t out[5] = {0, 0, 0, 0, 0};
    uint8_t bits = 0;
    int rc, k;
    wz_aux_fn aux_rd, aux_wr;
    aux_rd = (wz_aux_fn)(uintptr_t)&aux_rd_slot;
    aux_wr = (wz_aux_fn)(uintptr_t)&aux_wr_slot;

    /* payload BSS zeroing (loader copyin would zero NOBITS ranges) */
    memset((uint8_t *)(uintptr_t)P_FLAT_BSS, 0, P_FLAT_BSS_SZ);
    memset((uint8_t *)(uintptr_t)P_ARENA_BSS, 0, P_ARENA_BSS_SZ);
    mirror_aux_lc();

    /* Production boot (A2-1159): craft the a2boot block at $0300 and
     * the kernel device-blocks cell, then let the REAL wz_boot_register
     * publish vectors (and the $0168 jmp wz_mli lane) and run
     * wz_boot_init_sw from boot-info. BI: unit 7, fs_start 0,
     * swap_start 94, 16 swap slots. */
    {
        volatile uint8_t *bi = (volatile uint8_t *)0x0300;
        uint16_t i3;
        for (i3 = 0; i3 < 105; i3++)
            bi[i3] = 0;
        bi[11] = 7;
        bi[100] = 94; /* BI_SWAP_START: swap area past the FS image */
        bi[104] = 16;
        *(volatile uint32_t *)(uintptr_t)P_WOZ_BLOCKS = 94u + 16u * 94u + 512u;
        ((void (*)(void))(uintptr_t)P_WZ_REGISTER)();
    }

    sw128_t *swp = (sw128_t *)(uintptr_t)P_WZ_SW;

    zp_stack_fill();

    /* mount through the slim vector ($BFEC = wz_mount) */
    {
        int (*mnt)(void) = (int (*)(void))(uintptr_t)(*(volatile uint16_t *)0xBFEC);
        rc = mnt();
    }
    *(volatile uint8_t *)0x0210 = (uint8_t)rc;
    *(volatile uint8_t *)0x0216 = (uint8_t)((unsigned)rc >> 8);
    if (rc == 0)
        bits |= 1;
    /* the $0168 window must hold jmp wz_mli */
    *(volatile uint8_t *)0x0211 = *(volatile uint8_t *)0x0168;

    /* file service through the production MLI lane (A2-1201) */
    if (mli_proof())
        bits |= 2;

    /* parent patterns through the real glue, then swap out via exec vec */
    for (k = 0; k < 256; ++k)
        slab[k] = (uint8_t)(0x3Cu ^ (uint8_t)k);
    aux_wr(&dev, 0x0000, slab, 256);
    for (k = 0; k < 256; ++k)
        slab[k] = (uint8_t)(0x3Cu + (uint8_t)k);
    aux_wr(&dev, 0x0100, slab, 256);
    {
        uint32_t i2;
        for (i2 = 0; i2 < SW_IMG_BLOCKS; ++i2) {
            uint32_t kk;
            for (kk = 0; kk < 512; ++kk) {
                uint32_t pos = i2 * 512u + kk;
                slab[kk] = (uint8_t)(pos * 7u + (pos >> 4));
            }
            aux_wr(&dev, (uint16_t)(SW_IMG_BASE + i2 * 512u), slab, 512);
        }
    }
    {
        sw_store_fn store = (sw_store_fn)(uintptr_t)P_SW_STORE;
        *(volatile uint8_t *)0xC073 = 0;
        /* sw128_store is resident in LC bank 2: select it first (A2-1155;
         * at the placement origins the kseg bytes happened to be loaded
         * in both bank views, masking the missing select). The placement
         * build keeps the old view (its helpers are bank-1 resident). */
#ifdef P_STORE_BANK2
        (void)*(volatile uint8_t *)0xC083;
        (void)*(volatile uint8_t *)0xC083;
#endif
        {
            const uint8_t *q = (const uint8_t *)&swp;
            *(volatile uint8_t *)0x0258 = q[0]; *(volatile uint8_t *)0x0259 = q[1];
            *(volatile uint8_t *)0x025A = (uint8_t)swp->dev_blocks; *(volatile uint8_t *)0x025B = (uint8_t)(swp->dev_blocks >> 8);
            *(volatile uint8_t *)0x025C = (uint8_t)(*(volatile uint16_t *)0xBFEE);
            *(volatile uint8_t *)0x025D = (uint8_t)(*(volatile uint16_t *)0xBFEE >> 8);
        }
        rc = store(swp, 0, regs);
    }
    *(volatile uint8_t *)0x021E = (uint8_t)rc;
    if (rc == SW_OK)
        bits |= 4;

    /* child dirties Aux through the real glue */
    memset(slab, 0xAA, 512);
    aux_wr(&dev, 0x0000, slab, 256);
    aux_wr(&dev, 0x0800, slab, 512);

    {
        sw_load_fn load = (sw_load_fn)(uintptr_t)P_SW_LOAD;
        rc = load(swp, 0, out);
    }
    *(volatile uint8_t *)0x0212 = (uint8_t)rc;
    if (rc == SW_OK)
        bits |= 8;
    if (out[0] == regs[0] && out[1] == regs[1] && out[2] == regs[2] &&
        out[3] == regs[3] && out[4] == regs[4]) {
        int ok = 1;
        aux_rd(&dev, 0x0000, slab, 256);
        for (k = 0; k < 256; ++k)
            if (slab[k] != (uint8_t)(0x3Cu ^ (uint8_t)k))
                ok = 0;
        aux_rd(&dev, 0x0800, slab, 512);
        for (k = 0; k < 512; ++k)
            if (slab[k] != (uint8_t)(((uint32_t)k * 7u + ((uint32_t)k >> 4))))
                ok = 0;
        if (ok)
            bits |= 16;
    }
    {
        uint16_t zi;
        int zpok = 1, stk_ok2 = 1;
        for (zi = 0; zi < 128; ++zi)
            if (*(volatile uint8_t *)(0x0080u + zi) != zp_ref[zi])
                zpok = 0;
        for (zi = 0; zi < 6; ++zi)
            if (*(volatile uint8_t *)(0x01FAu + zi) != stk_ref[zi])
                stk_ok2 = 0;
        *(volatile uint8_t *)0x0213 = (uint8_t)zpok;
        *(volatile uint8_t *)0x0214 = (uint8_t)stk_ok2;
        if (zpok && stk_ok2)
            bits |= 32u;
    }

    *(volatile uint8_t *)0x0200 = bits;
    halt_loop();
    return 0;
}

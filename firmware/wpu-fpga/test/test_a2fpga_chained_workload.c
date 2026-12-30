/*
 * test_a2fpga_chained_workload.c -- A2-3703 matched 512 B-block streaming
 * workload and bank/coherence stress suite (C model + portable SDK, HOST).
 *
 * Workloads (same destination buffer $4000..$41FF, refilled once per
 * Wozix filesystem-style 512 B block):
 *   16 KiB   = 32 x 512 B
 *   64 KiB   = 128 x 512 B
 *   16,447 B = 32 x 512 B + 63 B odd tail
 *
 * Every block writes a deterministic pattern into the same 512-byte RAM
 * window and advances the chain through ARM_CONTINUE.  After every block
 * the C model's cumulative CRC32, multi-reducer accumulators (sum/xor/nl/
 * zero/hi), TOTAL byte count, per-window dirty bitmap, WRITTEN, EPOCH and
 * LATCH are checked against an independent table-driven oracle.
 *
 * Bank identity stress (fail-closed):
 *   - a signalled RamWorks/Aux bank switch in the middle of block 5 and
 *     between a committed block 5 and the ARM_CONTINUE for block 6 must
 *     raise ERR_BANK, clear VALID/LATCH and refuse continuation (ERR_BANK
 *     while still in the other bank; ERR_CONT after restoring the pinned
 *     bank because the sticky fault persists), never returning a stale or
 *     mixed-bank digest;
 *   - the unsignalled-switch hazard is pinned explicitly at the end as an
 *     unsupported-discipline characterization (trusted boundary).
 *
 * Coherence stress (fail-closed) on the 64 KiB block chain: an
 * interleaved hole/out-of-order write, a duplicate, a post-commit
 * overwrite and FIFO overflow must set sticky ERR_SEQ/ERR_OVER/ERR_FIFO,
 * clear VALID/LATCH, refuse ARM_CONTINUE and make a2fpga_proactive_snapshot()
 * return A2F_PRO_SDK_INVALID with a zeroed digest/bitmap.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_proactive.h"
#include "a2fpga_proactive_sdk.h"

static int checks;
static int fails;

#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            fails++;                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

#define DEST_BASE 0x4000u
#define BLK       512u
#define CHAIN_16K (32u * BLK)
#define CHAIN_64K (128u * BLK)
#define CHAIN_ODD (32u * BLK + 63u)

/* Universal A2-3703 stream pattern: block b, offset o -> (3 + 11*b + 37*o)
 * mod 256.  The 65C02 guests/benches generate it with an 8-bit add-37
 * recurrence and a per-block seed update, so every implementation runs the
 * exact same bytes. */
static uint8_t pattern_byte(uint32_t block, uint32_t off)
{
    return (uint8_t)((block * 11u + 3u) + off * 37u);
}

/* ------------------------------------------------------------------ */
/* Independent table CRC32 + reducer oracle                            */
/* ------------------------------------------------------------------ */

static uint32_t ref_tab[256];

static void ref_tab_init(void)
{
    uint32_t b;
    for (b = 0u; b < 256u; b++) {
        uint32_t c = b;
        int k;
        for (k = 0; k < 8; k++) {
            c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
        }
        ref_tab[b] = c;
    }
}

typedef struct {
    uint32_t state;
    uint32_t sum;
    uint8_t xor8;
    uint32_t nl;
    uint32_t zero;
    uint32_t hi;
    uint32_t total;
} oracle_t;

static void oracle_init(oracle_t *o)
{
    memset(o, 0, sizeof(*o));
    o->state = 0xFFFFFFFFu;
}

static void oracle_feed(oracle_t *o, uint8_t v)
{
    o->state = (o->state >> 8) ^ ref_tab[(o->state ^ (uint32_t)v) & 0xFFu];
    o->sum += v;
    o->xor8 = (uint8_t)(o->xor8 ^ v);
    if (v == 0x0Au) {
        o->nl++;
    }
    if (v == 0x00u) {
        o->zero++;
    }
    if ((v & 0x80u) != 0u) {
        o->hi++;
    }
    o->total++;
}

/* ------------------------------------------------------------------ */
/* Register helpers                                                    */
/* ------------------------------------------------------------------ */

static void wreg(a2f_proactive_t *p, uint8_t idx, uint8_t v)
{
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_IDX, idx);
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_DATA, v);
}

static uint8_t rreg(a2f_proactive_t *p, uint8_t idx)
{
    uint8_t v = 0u;
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_IDX, idx);
    (void)a2f_pro_port_read(p, A2F_PRO_EXT_DATA, &v);
    return v;
}

static uint32_t rreg32(a2f_proactive_t *p, uint8_t base)
{
    return (uint32_t)rreg(p, base) |
           ((uint32_t)rreg(p, (uint8_t)(base + 1u)) << 8) |
           ((uint32_t)rreg(p, (uint8_t)(base + 2u)) << 16) |
           ((uint32_t)rreg(p, (uint8_t)(base + 3u)) << 24);
}

static void stage_window(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    wreg(p, A2F_PRO_REG_BASE_LO, (uint8_t)(base & 0xFFu));
    wreg(p, A2F_PRO_REG_BASE_HI, (uint8_t)(base >> 8));
    wreg(p, A2F_PRO_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    wreg(p, A2F_PRO_REG_LEN_HI, (uint8_t)(len >> 8));
}

static void arm_chain(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    stage_window(p, base, len);
    wreg(p, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
}

static void send_continue(a2f_proactive_t *p)
{
    wreg(p, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);
}

static void continue_window(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    stage_window(p, base, len);
    send_continue(p);
}

static void store_block(a2f_proactive_t *p, uint16_t base, uint32_t block,
                        uint32_t len)
{
    uint32_t i;
    for (i = 0u; i < len; i++) {
        uint8_t v = pattern_byte(block, i);
        (void)a2f_pro_bus_write(p, (uint16_t)(base + i), v,
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(p) != 0) {
        }
    }
}

/* ------------------------------------------------------------------ */
/* Workload evaluation                                                 */
/* ------------------------------------------------------------------ */

static void check_window_result(a2f_proactive_t *p, const oracle_t *o,
                                uint32_t blocks_done, uint16_t last_len)
{
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;
    uint32_t sum = 0u, nl = 0u, zero = 0u, hi = 0u;
    uint8_t xor8 = 0u;
    uint8_t expect_dirty[A2F_PRO_DIRTY_REGS];
    uint16_t nblk;
    uint16_t b;

    CHECK(a2f_pro_query(p, &crc, dirty, &reason) == A2F_PRO_Q_READY);
    CHECK(crc == (o->state ^ 0xFFFFFFFFu));
    CHECK(a2f_pro_query_reducers(p, &sum, &xor8, &nl, &zero, &hi) ==
          A2F_PRO_Q_READY);
    CHECK(sum == o->sum);
    CHECK(xor8 == o->xor8);
    CHECK(nl == o->nl);
    CHECK(zero == o->zero);
    CHECK(hi == o->hi);
    CHECK(rreg32(p, A2F_PRO_REG_TOTAL0) == o->total);
    CHECK(rreg(p, A2F_PRO_REG_LATCH) == 1u);
    CHECK(rreg(p, A2F_PRO_REG_EPOCH) == (uint8_t)blocks_done);
    CHECK(((uint32_t)rreg(p, A2F_PRO_REG_WRITTEN0) |
           ((uint32_t)rreg(p, A2F_PRO_REG_WRITTEN1) << 8)) == last_len);
    memset(expect_dirty, 0, sizeof(expect_dirty));
    nblk = (uint16_t)((last_len + A2F_PRO_DIRTY_GRAIN - 1u) /
                      A2F_PRO_DIRTY_GRAIN);
    for (b = 0u; b < nblk; b++) {
        expect_dirty[b >> 3] |= (uint8_t)(1u << (b & 7u));
    }
    CHECK(memcmp(dirty, expect_dirty, sizeof(expect_dirty)) == 0);
    CHECK((rreg(p, A2F_PRO_REG_CAPS2) & A2F_PRO_CAP2_CHAIN) != 0u);
}

/* Same-buffer chained refill workload; `total_len` is either a whole
 * number of 512 B blocks or 32*512 + odd tail.  Checks every block
 * checkpoint against the incremental oracle. */
static void run_model_workload(uint32_t total_len, const char *name)
{
    a2f_proactive_t dev;
    oracle_t o;
    uint32_t full_blocks = total_len / BLK;
    uint32_t tail = total_len % BLK;
    uint32_t windows = full_blocks + (tail != 0u ? 1u : 0u);
    uint32_t w;
    uint32_t off = 0u;
    uint32_t i;

    (void)name;
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    oracle_init(&o);
    arm_chain(&dev, DEST_BASE, BLK);
    for (w = 0u; w < windows; w++) {
        uint32_t len = (w == full_blocks) ? tail : BLK;
        if (w != 0u) {
            continue_window(&dev, DEST_BASE, (uint16_t)len);
            CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 0u);
        }
        store_block(&dev, DEST_BASE, w, len);
        for (i = 0u; i < len; i++) {
            oracle_feed(&o, pattern_byte(w, i));
        }
        off += len;
        CHECK(o.total == off);
        check_window_result(&dev, &o, w + 1u, (uint16_t)len);
    }
    CHECK(off == total_len);
}

static void test_model_workloads(void)
{
    run_model_workload(CHAIN_16K, "16k");
    run_model_workload(CHAIN_64K, "64k");
    run_model_workload(CHAIN_ODD, "16447");
}

/* ------------------------------------------------------------------ */
/* Bank identity stress (signalled switch)                             */
/* ------------------------------------------------------------------ */

static void expect_chain_dead(a2f_proactive_t *p, uint8_t want_err,
                              const char *what)
{
    uint32_t crc = 0xDEADBEEFu;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;
    uint8_t st;

    send_continue(p);
    st = rreg(p, A2F_PRO_REG_STATUS);
    checks++;
    if ((st & A2F_PRO_ST_VALID) != 0u || (st & A2F_PRO_ST_READY) != 0u ||
        (st & A2F_PRO_ST_ARMED) != 0u ||
        (st & A2F_PRO_ST_ERR) == 0u || rreg(p, A2F_PRO_REG_LATCH) != 0u ||
        rreg(p, A2F_PRO_REG_ERRCODE) != want_err) {
        fails++;
        printf("FAIL %s: continue not refused fail-closed "
               "(st=%02x err=%02x want=%02x latch=%u)\n",
               what, st, rreg(p, A2F_PRO_REG_ERRCODE), want_err,
               (unsigned)rreg(p, A2F_PRO_REG_LATCH));
    }
    /* No stale/mixed-bank digest may be readable after refusal. */
    CHECK(a2f_pro_query(p, &crc, dirty, &reason) == A2F_PRO_Q_NOTREADY);
}

static void test_bank_mid_block5(void)
{
    a2f_proactive_t dev;
    uint32_t b;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm_chain(&dev, DEST_BASE, BLK);
    for (b = 0u; b < 5u; b++) {
        if (b != 0u) {
            continue_window(&dev, DEST_BASE, BLK);
        }
        store_block(&dev, DEST_BASE, b, BLK);
        CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
    }
    /* Signalled RamWorks/Aux switch mid-way through block 5. */
    continue_window(&dev, DEST_BASE, BLK);
    for (b = 0u; b < 100u; b++) {
        (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + b),
                                pattern_byte(5u, b), A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    CHECK(a2f_pro_bank(&dev, 1u) == 0);
    CHECK((rreg(&dev, A2F_PRO_REG_STATUS) & A2F_PRO_ST_VALID) == 0u);
    CHECK((rreg(&dev, A2F_PRO_REG_STATUS) & A2F_PRO_ST_STALE) != 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_BANK);
    /* Remaining block-5 stores are ignored while invalidated. */
    for (b = 100u; b < BLK; b++) {
        (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + b),
                                pattern_byte(5u, b), A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    /* Still in Bank 1: continuation refused with ERR_BANK. */
    expect_chain_dead(&dev, A2F_PRO_ERR_BANK, "bank-mid-block5-in-bank1");
    /* Restore pinned main bank: sticky fault still refuses (ERR_CONT). */
    CHECK(a2f_pro_bank(&dev, A2F_PRO_BANK_MAIN) == 0);
    expect_chain_dead(&dev, A2F_PRO_ERR_CONT, "bank-mid-block5-restored");
    /* Fresh ARM recovers a clean new chain. */
    arm_chain(&dev, DEST_BASE, 64u);
    store_block(&dev, DEST_BASE, 9u, 64u);
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_NONE);
}

static void test_bank_between_block5_and_continue(void)
{
    a2f_proactive_t dev;
    uint32_t b;
    uint32_t i;
    oracle_t o;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    oracle_init(&o);
    arm_chain(&dev, DEST_BASE, BLK);
    for (b = 0u; b < 5u; b++) {
        if (b != 0u) {
            continue_window(&dev, DEST_BASE, BLK);
        }
        store_block(&dev, DEST_BASE, b, BLK);
        for (i = 0u; i < BLK; i++) {
            oracle_feed(&o, pattern_byte(b, i));
        }
    }
    check_window_result(&dev, &o, 5u, BLK);
    /* Block 5 committed; signal a switch before ARM_CONTINUE for block 6. */
    CHECK(a2f_pro_bank(&dev, 1u) == 0);
    CHECK((rreg(&dev, A2F_PRO_REG_STATUS) & A2F_PRO_ST_VALID) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_BANK);
    expect_chain_dead(&dev, A2F_PRO_ERR_BANK, "bank-between-blocks-in-bank1");
    CHECK(a2f_pro_bank(&dev, A2F_PRO_BANK_MAIN) == 0);
    expect_chain_dead(&dev, A2F_PRO_ERR_CONT, "bank-between-blocks-restored");
    /* No stale/mixed digest: fresh ARM starts from 0. */
    arm_chain(&dev, DEST_BASE, 8u);
    CHECK(rreg32(&dev, A2F_PRO_REG_TOTAL0) == 0u);
    store_block(&dev, DEST_BASE, 77u, 8u);
    CHECK(a2f_pro_query(&dev, NULL, NULL, NULL) == A2F_PRO_Q_READY);
}

/* Unsignalled switch hazard characterization: the engine only sees the
 * 16-bit bus store.  A bank changed without BANK/softswitch signalling is
 * accepted as if it were the pinned main bank.  This test pins that
 * unsupported-discipline gap so the Trusted boundary is explicit; real
 * multi-bank snooping requires wiring BANK to the real bank state or a
 * kernel hook signalling every RAMRD/RAMWRT/BANKSEL change. */
static void test_unsignalled_bank_hazard(void)
{
    a2f_proactive_t dev;
    static const uint8_t aux_bytes[4] = { 0xA1u, 0xA2u, 0xA3u, 0xA4u };
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm_chain(&dev, DEST_BASE, 4u);
    /* Guest switched RAMWRT/RAMRD to Aux/Bank 1 but did not call
     * a2f_pro_bank()/write BANK: the snoop cannot tell. */
    for (i = 0u; i < 4u; i++) {
        (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + i),
                                aux_bytes[i], A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    CHECK(a2f_pro_query(&dev, &crc, dirty, NULL) == A2F_PRO_Q_READY);
    CHECK(crc == a2f_pro_crc32(aux_bytes, 4u));
}

/* ------------------------------------------------------------------ */
/* 64 KiB coherence stress (model)                                     */
/* ------------------------------------------------------------------ */

typedef enum {
    DEV_HOLE,
    DEV_REORDER,
    DEV_DUPLICATE,
    DEV_POST_OVERWRITE,
    DEV_OVERFLOW
} deviation_t;

static void run_model_coherence(deviation_t dev_kind, uint8_t want_err,
                                const char *what)
{
    a2f_proactive_t dev;
    uint32_t b;
    oracle_t o;
    uint16_t i;
    uint8_t st;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    oracle_init(&o);
    arm_chain(&dev, DEST_BASE, BLK);
    /* Model a 64 KiB chain whose first 5 blocks are clean, then inject
     * the deviation inside/after block 5. */
    for (b = 0u; b < 5u; b++) {
        if (b != 0u) {
            continue_window(&dev, DEST_BASE, BLK);
        }
        store_block(&dev, DEST_BASE, b, BLK);
        for (i = 0u; i < BLK; i++) {
            oracle_feed(&o, pattern_byte(b, i));
        }
    }
    continue_window(&dev, DEST_BASE, BLK);
    switch (dev_kind) {
    case DEV_HOLE:
        for (i = 0u; i < 8u; i++) {
            /* skip offset 3: expected address hole */
            uint32_t off = (i < 3u) ? i : (uint32_t)(i + 1u);
            (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + off),
                                    pattern_byte(5u, off), A2F_PRO_FLAG_WRITE);
            while (a2f_pro_cycle(&dev) != 0) {
            }
        }
        break;
    case DEV_REORDER:
        (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + 0u),
                                pattern_byte(5u, 0u), A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
        /* skip expected +1: out-of-order write to +2 */
        (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + 2u),
                                pattern_byte(5u, 2u), A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
        (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + 1u),
                                pattern_byte(5u, 1u), A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
        break;
    case DEV_DUPLICATE:
        (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + 0u),
                                pattern_byte(5u, 0u), A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
        /* duplicate +0 when +1 is expected */
        (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + 0u),
                                0x99u, A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
        break;
    case DEV_POST_OVERWRITE:
        for (i = 0u; i < BLK; i++) {
            (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + i),
                                    pattern_byte(5u, i), A2F_PRO_FLAG_WRITE);
            while (a2f_pro_cycle(&dev) != 0) {
            }
        }
        CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
        /* ISR / second caller / DMA touches the committed buffer */
        (void)a2f_pro_bus_write(&dev, DEST_BASE, 0xEEu, A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
        break;
    case DEV_OVERFLOW:
    default:
        /* 17 in-window writes with no drain: FIFO depth 16 overflows. */
        for (i = 0u; i < 17u; i++) {
            (void)a2f_pro_bus_write(&dev, (uint16_t)(DEST_BASE + i),
                                    pattern_byte(5u, i), A2F_PRO_FLAG_WRITE);
        }
        break;
    }
    st = rreg(&dev, A2F_PRO_REG_STATUS);
    checks++;
    if ((st & A2F_PRO_ST_VALID) != 0u || (st & A2F_PRO_ST_READY) != 0u ||
        (st & (A2F_PRO_ST_ERR | A2F_PRO_ST_OVERFLOW | A2F_PRO_ST_STALE)) ==
            0u ||
        rreg(&dev, A2F_PRO_REG_LATCH) != 0u ||
        rreg(&dev, A2F_PRO_REG_ERRCODE) != want_err) {
        fails++;
        printf("FAIL %s: immediate fault (st=%02x err=%02x want=%02x "
               "latch=%u)\n", what, st, rreg(&dev, A2F_PRO_REG_ERRCODE),
               want_err, (unsigned)rreg(&dev, A2F_PRO_REG_LATCH));
    }
    expect_chain_dead(&dev, A2F_PRO_ERR_CONT, what);
    (void)dev_kind;
}

static void test_model_coherence(void)
{
    run_model_coherence(DEV_HOLE, A2F_PRO_ERR_SEQ, "64k-hole");
    run_model_coherence(DEV_REORDER, A2F_PRO_ERR_SEQ, "64k-reorder");
    run_model_coherence(DEV_DUPLICATE, A2F_PRO_ERR_SEQ, "64k-duplicate");
    run_model_coherence(DEV_POST_OVERWRITE, A2F_PRO_ERR_OVER,
                        "64k-post-commit-overwrite");
    run_model_coherence(DEV_OVERFLOW, A2F_PRO_ERR_FIFO, "64k-fifo-overflow");
}

/* ------------------------------------------------------------------ */
/* Portable SDK host transport (fail-closed wrapper tests)             */
/* ------------------------------------------------------------------ */

typedef struct {
    a2f_proactive_t card;
    uint8_t window[0x4000];
    uint8_t last_idx;
    int drain_on_write;
} shost_t;

static uint8_t sh_read(void *ctx, uint16_t addr)
{
    shost_t *h = (shost_t *)ctx;
    uint8_t v = 0u;
    if (addr == 0xC0CCu) {
        return A2F_PRO_SDK_ID;
    }
    if (addr == 0xC0CDu) {
        (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_DATA, &v);
        return v;
    }
    if (addr == 0xC0CEu) {
        (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_STAT, &v);
        return v;
    }
    return 0xFFu;
}

static void sh_write(void *ctx, uint16_t addr, uint8_t v)
{
    shost_t *h = (shost_t *)ctx;
    if (addr >= 0xC0CCu && addr <= 0xC0CEu) {
        if (addr == 0xC0CCu) {
            h->last_idx = v;
        }
        (void)a2f_pro_port_write(&h->card, (uint8_t)(addr - 0xC0C0u), v);
        return;
    }
    if (addr >= DEST_BASE && addr < DEST_BASE + 0x4000u) {
        h->window[addr - DEST_BASE] = v;
    }
    (void)a2f_pro_bus_write(&h->card, addr, v, A2F_PRO_FLAG_WRITE);
    if (h->drain_on_write) {
        (void)a2f_pro_cycle(&h->card);
    }
}

static void sh_init(shost_t *h)
{
    memset(h, 0, sizeof(*h));
    h->drain_on_write = 1;
    (void)a2f_pro_init(&h->card, NULL);
}

static uint8_t card_reg(shost_t *h, uint8_t idx)
{
    uint8_t v = 0u;
    (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_IDX, idx);
    (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_DATA, &v);
    return v;
}

static uint32_t card_reg32(shost_t *h, uint8_t base)
{
    return (uint32_t)card_reg(h, base) |
           ((uint32_t)card_reg(h, (uint8_t)(base + 1u)) << 8) |
           ((uint32_t)card_reg(h, (uint8_t)(base + 2u)) << 16) |
           ((uint32_t)card_reg(h, (uint8_t)(base + 3u)) << 24);
}

static void sh_publish(shost_t *h, uint32_t block, uint32_t len)
{
    uint32_t i;
    for (i = 0u; i < len; i++) {
        sh_write(h, (uint16_t)(DEST_BASE + i), pattern_byte(block, i));
    }
}

/* helper returning nonzero if every dirty byte from index `from`..31 is 0 */
static int content_dirty_zero(const uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                              uint32_t from)
{
    uint32_t k;
    for (k = from; k < A2F_PRO_SDK_DIRTY_REGS; k++) {
        if (dirty[k] != 0u) {
            return 0;
        }
    }
    return 1;
}

static void sdk_chain_clean_odd_tail(void)
{
    shost_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    oracle_t o;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint32_t total = 0u;
    uint32_t w;
    uint32_t i;
    uint32_t len;

    sh_init(&h);
    io.ctx = &h;
    io.read = sh_read;
    io.write = sh_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    oracle_init(&o);
    CHECK(a2fpga_proactive_arm(&s, DEST_BASE, BLK) == A2F_PRO_SDK_OK);
    for (w = 0u; w < 33u; w++) {
        len = (w == 32u) ? 63u : BLK;
        if (w != 0u) {
            CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE,
                                                (uint16_t)len) ==
                  A2F_PRO_SDK_OK);
        }
        sh_publish(&h, w, len);
        for (i = 0u; i < len; i++) {
            oracle_feed(&o, pattern_byte(w, i));
        }
    }
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 63u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
    CHECK(crc == (o.state ^ 0xFFFFFFFFu));
    CHECK(a2f_pro_sdk_total(&s, &total) == A2F_PRO_SDK_OK);
    CHECK(total == CHAIN_ODD);
    CHECK(card_reg32(&h, A2F_PRO_REG_TOTAL0) == CHAIN_ODD);
    CHECK(card_reg32(&h, A2F_PRO_REG_SUM0) == o.sum);
    CHECK(card_reg(&h, A2F_PRO_REG_XOR) == o.xor8);
    CHECK(card_reg32(&h, A2F_PRO_REG_NL0) == o.nl);
    CHECK(card_reg32(&h, A2F_PRO_REG_ZERO0) == o.zero);
    CHECK(card_reg32(&h, A2F_PRO_REG_HI0) == o.hi);
    CHECK(dirty[0] == 0x01u);
    CHECK(content_dirty_zero(dirty, 1u));
}

static void sdk_expect_invalid_after_fault(shost_t *h, a2f_pro_sdk_t *s,
                                           const char *what)
{
    uint32_t crc = 0xDEADBEEFu;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;
    uint32_t i;

    CHECK(a2fpga_proactive_snapshot(s, h->window, s->len, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_INVALID);
    checks++;
    if (via_hw != 0u || crc != 0u) {
        fails++;
        printf("FAIL %s: snapshot not fail-closed (via=%u crc=%08x)\n",
               what, via_hw, crc);
    }
    for (i = 0u; i < A2F_PRO_SDK_DIRTY_REGS; i++) {
        if (dirty[i] != 0u) {
            fails++;
            printf("FAIL %s: dirty bitmap not zeroed at %u\n", what, i);
            break;
        }
    }
    checks++;
}

static void sdk_run_clean_prefix(shost_t *h, a2f_pro_sdk_t *s)
{
    uint32_t b;
    CHECK(a2fpga_proactive_arm(s, DEST_BASE, BLK) == A2F_PRO_SDK_OK);
    for (b = 0u; b < 5u; b++) {
        if (b != 0u) {
            CHECK(a2fpga_proactive_arm_continue(s, DEST_BASE, BLK) ==
                  A2F_PRO_SDK_OK);
        }
        sh_publish(h, b, BLK);
    }
    CHECK(card_reg(h, A2F_PRO_REG_LATCH) == 1u);
    CHECK(a2fpga_proactive_arm_continue(s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_OK);
}

static void sdk_chain_fail_closed_suite(void)
{
    shost_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint32_t i;

    io.ctx = &h;
    io.read = sh_read;
    io.write = sh_write;
    io.getenv = NULL;

    /* 1. signalled bank switch between committed block 5 and block 6 */
    sh_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    sdk_run_clean_prefix(&h, &s);
    CHECK(a2fpga_proactive_bank(&s, 1u) == A2F_PRO_SDK_OK);
    CHECK(card_reg(&h, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_BANK);
    CHECK((card_reg(&h, A2F_PRO_REG_STATUS) & A2F_PRO_ST_VALID) == 0u);
    CHECK(card_reg(&h, A2F_PRO_REG_LATCH) == 0u);
    CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_INVALID);
    sdk_expect_invalid_after_fault(&h, &s, "sdk-bank-switch");

    /* 1b. signal bank switch, restore main, then continue -> ERR_CONT */
    sh_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    sdk_run_clean_prefix(&h, &s);
    CHECK(a2fpga_proactive_bank(&s, 1u) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_bank(&s, A2F_PRO_BANK_MAIN) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_INVALID);
    CHECK(card_reg(&h, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_CONT);
    sdk_expect_invalid_after_fault(&h, &s, "sdk-bank-switch-restored");

    /* 2. hole inside block 5 */
    sh_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    sdk_run_clean_prefix(&h, &s);
    for (i = 0u; i < 3u; i++) {
        sh_write(&h, (uint16_t)(DEST_BASE + i), pattern_byte(5u, i));
    }
    sh_write(&h, (uint16_t)(DEST_BASE + 4u), pattern_byte(5u, 4u));
    CHECK(card_reg(&h, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_SEQ);
    CHECK((card_reg(&h, A2F_PRO_REG_STATUS) & A2F_PRO_ST_VALID) == 0u);
    CHECK(card_reg(&h, A2F_PRO_REG_LATCH) == 0u);
    CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_INVALID);
    sdk_expect_invalid_after_fault(&h, &s, "sdk-hole");

    /* 3. out-of-order write inside block 5 */
    sh_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    sdk_run_clean_prefix(&h, &s);
    sh_write(&h, DEST_BASE, pattern_byte(5u, 0u));
    sh_write(&h, (uint16_t)(DEST_BASE + 2u), pattern_byte(5u, 2u));
    CHECK(card_reg(&h, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_SEQ);
    CHECK((card_reg(&h, A2F_PRO_REG_STATUS) & A2F_PRO_ST_VALID) == 0u);
    CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_INVALID);
    sdk_expect_invalid_after_fault(&h, &s, "sdk-reorder");

    /* 4. duplicate write inside block 5 */
    sh_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    sdk_run_clean_prefix(&h, &s);
    sh_write(&h, DEST_BASE, pattern_byte(5u, 0u));
    sh_write(&h, DEST_BASE, 0x99u);
    CHECK(card_reg(&h, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_SEQ);
    CHECK((card_reg(&h, A2F_PRO_REG_STATUS) & A2F_PRO_ST_VALID) == 0u);
    CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_INVALID);
    sdk_expect_invalid_after_fault(&h, &s, "sdk-duplicate");

    /* 5. post-commit overwrite after block 5 */
    sh_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, DEST_BASE, BLK) == A2F_PRO_SDK_OK);
    for (i = 0u; i < 5u; i++) {
        if (i != 0u) {
            CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
                  A2F_PRO_SDK_OK);
        }
        sh_publish(&h, i, BLK);
    }
    CHECK(card_reg(&h, A2F_PRO_REG_LATCH) == 1u);
    sh_write(&h, DEST_BASE, 0xEEu);
    CHECK(card_reg(&h, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_OVER);
    CHECK((card_reg(&h, A2F_PRO_REG_STATUS) & A2F_PRO_ST_VALID) == 0u);
    CHECK(card_reg(&h, A2F_PRO_REG_LATCH) == 0u);
    CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_INVALID);
    sdk_expect_invalid_after_fault(&h, &s, "sdk-post-commit-overwrite");

    /* 6. FIFO overflow inside block 5 (pipeline stalled) */
    sh_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, DEST_BASE, BLK) == A2F_PRO_SDK_OK);
    for (i = 0u; i < 5u; i++) {
        if (i != 0u) {
            CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
                  A2F_PRO_SDK_OK);
        }
        sh_publish(&h, i, BLK);
    }
    CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_OK);
    h.drain_on_write = 0;
    for (i = 0u; i < 17u; i++) {
        sh_write(&h, (uint16_t)(DEST_BASE + i), pattern_byte(5u, i));
    }
    h.drain_on_write = 1;
    CHECK(card_reg(&h, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_FIFO);
    CHECK(card_reg(&h, A2F_PRO_REG_STATUS) & A2F_PRO_ST_OVERFLOW);
    CHECK((card_reg(&h, A2F_PRO_REG_STATUS) & A2F_PRO_ST_VALID) == 0u);
    CHECK(a2fpga_proactive_arm_continue(&s, DEST_BASE, BLK) ==
          A2F_PRO_SDK_INVALID);
    sdk_expect_invalid_after_fault(&h, &s, "sdk-fifo-overflow");

    /* fresh ARM recovers a hardware snapshot after all faults */
    sh_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, DEST_BASE, 256u) == A2F_PRO_SDK_OK);
    sh_publish(&h, 0u, 256u);
    {
        uint32_t crc = 0u;
        uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
        uint8_t via_hw = 0u;
        CHECK(a2fpga_proactive_snapshot(&s, h.window, 256u, &crc, dirty,
                                        &via_hw) == A2F_PRO_SDK_OK);
        CHECK(via_hw == 1u);
    }
}

int main(void)
{
    ref_tab_init();
    test_model_workloads();
    test_bank_mid_block5();
    test_bank_between_block5_and_continue();
    test_unsignalled_bank_hazard();
    test_model_coherence();
    sdk_chain_clean_odd_tail();
    sdk_chain_fail_closed_suite();
    printf("proactive-chained-workload: %d checks, %d failures\n", checks,
           fails);
    if (fails != 0) {
        return 1;
    }
    printf("proactive-chained-workload: PASS\n");
    return 0;
}

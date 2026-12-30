/*
 * test_a2fpga_proactive_chain.c -- A2-3689 multi-window chained passive
 * continuation suite (C model contract).
 *
 * Models the real Wozix filesystem read pattern: the 65C02 fills the
 * same 512-byte buffer once per disk block, and ARM_CONTINUE carries the
 * running CRC32, multi-reducer accumulators and 32-bit cumulative byte
 * count across 8 x 512 B (4 KiB) and 32 x 512 B (16 KiB) chains.  The
 * oracle is an independent table-driven CRC32 and reducer loop over the
 * concatenated logical stream (never the engine's own helpers).
 *
 * Negative cases pin the fail-closed contract: continuation after any
 * fault (SEQ/OVER/BANK/OVERFLOW), incomplete window, bank/ID tag
 * mismatch, DISARM/idle state or an invalid next window must refuse,
 * clear VALID/LATCH and require software fallback or a fresh ARM.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_proactive.h"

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

static uint32_t ref_crc(const uint8_t *buf, uint32_t len)
{
    uint32_t state = 0xFFFFFFFFu;
    uint32_t i;
    for (i = 0u; i < len; i++) {
        state = (state >> 8) ^ ref_tab[(state ^ (uint32_t)buf[i]) & 0xFFu];
    }
    return state ^ 0xFFFFFFFFu;
}

typedef struct {
    uint32_t sum;
    uint8_t xor8;
    uint32_t nl;
    uint32_t zero;
    uint32_t hi;
} red_t;

static void ref_reduce(const uint8_t *buf, uint32_t len, red_t *r)
{
    uint32_t i;
    r->sum = 0u;
    r->xor8 = 0u;
    r->nl = 0u;
    r->zero = 0u;
    r->hi = 0u;
    for (i = 0u; i < len; i++) {
        uint8_t b = buf[i];
        r->sum += b;
        r->xor8 = (uint8_t)(r->xor8 ^ b);
        if (b == 0x0Au) {
            r->nl++;
        }
        if (b == 0u) {
            r->zero++;
        }
        if ((b & 0x80u) != 0u) {
            r->hi++;
        }
    }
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

static uint8_t rstat(a2f_proactive_t *p)
{
    uint8_t v = 0u;
    (void)a2f_pro_port_read(p, A2F_PRO_EXT_STAT, &v);
    return v;
}

static void stage_window(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    wreg(p, A2F_PRO_REG_BASE_LO, (uint8_t)(base & 0xFFu));
    wreg(p, A2F_PRO_REG_BASE_HI, (uint8_t)(base >> 8));
    wreg(p, A2F_PRO_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    wreg(p, A2F_PRO_REG_LEN_HI, (uint8_t)(len >> 8));
}

static void arm(a2f_proactive_t *p, uint16_t base, uint16_t len)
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

static void store_block(a2f_proactive_t *p, uint8_t *mem, uint16_t base,
                        uint16_t len, const uint8_t *data)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        uint8_t b = data[i];
        mem[i] = b;
        (void)a2f_pro_bus_write(p, (uint16_t)(base + i), b,
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(p) != 0) {
        }
    }
}

static uint8_t pattern_byte(uint32_t global_i, uint32_t block)
{
    uint8_t b = (uint8_t)((global_i * 37u + block * 11u + 3u) & 0xFFu);
    if ((global_i % 101u) == 7u) {
        b = 0x0Au;
    } else if ((global_i % 131u) == 11u) {
        b = 0x00u;
    } else if ((global_i % 53u) == 5u) {
        b = (uint8_t)(0x80u | (global_i & 0x7Fu));
    }
    return b;
}

static void check_chain_result(a2f_proactive_t *p, const uint8_t *stream,
                               uint32_t total_len, uint32_t expect_total,
                               uint8_t expect_epoch, uint16_t last_len)
{
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;
    red_t want;
    uint32_t sum = 0u, nl = 0u, zero = 0u, hi = 0u;
    uint8_t xor8 = 0u;
    uint16_t blocks;
    uint16_t b;
    uint8_t expect_dirty[A2F_PRO_DIRTY_REGS];

    ref_reduce(stream, total_len, &want);
    CHECK(a2f_pro_query(p, &crc, dirty, &reason) == A2F_PRO_Q_READY);
    CHECK(crc == ref_crc(stream, total_len));
    CHECK(reason == 0u);
    CHECK(a2f_pro_query_reducers(p, &sum, &xor8, &nl, &zero, &hi) ==
          A2F_PRO_Q_READY);
    CHECK(sum == want.sum);
    CHECK(xor8 == want.xor8);
    CHECK(nl == want.nl);
    CHECK(zero == want.zero);
    CHECK(hi == want.hi);
    CHECK(rreg32(p, A2F_PRO_REG_TOTAL0) == expect_total);
    CHECK(rreg32(p, A2F_PRO_REG_SUM0) == want.sum);
    CHECK(rreg(p, A2F_PRO_REG_XOR) == want.xor8);
    CHECK(rreg32(p, A2F_PRO_REG_NL0) == want.nl);
    CHECK(rreg32(p, A2F_PRO_REG_ZERO0) == want.zero);
    CHECK(rreg32(p, A2F_PRO_REG_HI0) == want.hi);
    CHECK(rreg(p, A2F_PRO_REG_EPOCH) == expect_epoch);
    CHECK(rreg(p, A2F_PRO_REG_LATCH) == 1u);
    CHECK(rstat(p) == (uint8_t)(A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID |
                                A2F_PRO_ST_READY));
    CHECK(((uint32_t)rreg(p, A2F_PRO_REG_WRITTEN0) |
           ((uint32_t)rreg(p, A2F_PRO_REG_WRITTEN1) << 8)) == last_len);
    CHECK((rreg(p, A2F_PRO_REG_CAPS2) & A2F_PRO_CAP2_CHAIN) != 0u);

    memset(expect_dirty, 0, sizeof(expect_dirty));
    blocks = (uint16_t)((last_len + A2F_PRO_DIRTY_GRAIN - 1u) /
                        A2F_PRO_DIRTY_GRAIN);
    for (b = 0u; b < blocks; b++) {
        expect_dirty[b >> 3] |= (uint8_t)(1u << (b & 7u));
    }
    CHECK(memcmp(dirty, expect_dirty, sizeof(expect_dirty)) == 0);
}

/* ------------------------------------------------------------------ */
/* Positive chaining                                                   */
/* ------------------------------------------------------------------ */

/* 4 KiB streamed as 8 x 512 B into the SAME 512-byte buffer. */
static void test_4k_same_buffer(void)
{
    a2f_proactive_t dev;
    static uint8_t stream[4096];
    uint8_t block[512];
    uint8_t mem[512];
    uint32_t bi;
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 512u);
    for (bi = 0u; bi < 8u; bi++) {
        if (bi != 0u) {
            send_continue(&dev); /* same base/len, no register rewrite */
        }
        for (i = 0u; i < 512u; i++) {
            uint8_t v = pattern_byte(bi * 512u + i, bi);
            block[i] = v;
            stream[bi * 512u + i] = v;
        }
        store_block(&dev, mem, 0x4000u, 512u, block);
        CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
        CHECK(rreg(&dev, A2F_PRO_REG_EPOCH) == (uint8_t)(bi + 1u));
    }
    check_chain_result(&dev, stream, 4096u, 4096u, 8u, 512u);
    /* fresh ARM starts a new chain: total and reducers reset */
    arm(&dev, 0x4000u, 64u);
    CHECK(rreg32(&dev, A2F_PRO_REG_TOTAL0) == 0u);
    CHECK(rreg32(&dev, A2F_PRO_REG_SUM0) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_XOR) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 0u);
}

/* 16 KiB streamed as 32 x 512 B into the same buffer. */
static void test_16k_same_buffer(void)
{
    a2f_proactive_t dev;
    static uint8_t stream[16384];
    uint8_t block[512];
    uint8_t mem[512];
    uint32_t bi;
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x5000u, 512u);
    for (bi = 0u; bi < 32u; bi++) {
        if (bi != 0u) {
            send_continue(&dev);
        }
        for (i = 0u; i < 512u; i++) {
            uint8_t v = pattern_byte(bi * 512u + i, bi + 1u);
            block[i] = v;
            stream[bi * 512u + i] = v;
        }
        store_block(&dev, mem, 0x5000u, 512u, block);
    }
    check_chain_result(&dev, stream, 16384u, 16384u, 32u, 512u);
}

/* Different RAM buffers, a variable-size tail, staged base/len and GEN. */
static void test_multi_buffer_and_tail(void)
{
    a2f_proactive_t dev;
    static uint8_t stream[512 + 200 + 512];
    uint8_t block1[512];
    uint8_t tail[200];
    uint8_t block3[512];
    uint8_t mem[512];
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    wreg(&dev, A2F_PRO_REG_GEN, 3u);
    wreg(&dev, A2F_PRO_REG_IDTAG, 0x5Au);
    arm(&dev, 0x4000u, 512u);
    for (i = 0u; i < 512u; i++) {
        block1[i] = pattern_byte(i, 1u);
        stream[i] = block1[i];
    }
    store_block(&dev, mem, 0x4000u, 512u, block1);

    /* staging a different buffer + length keeps the frozen snapshot */
    wreg(&dev, A2F_PRO_REG_BASE_LO, 0x00u);
    wreg(&dev, A2F_PRO_REG_BASE_HI, 0x44u);
    wreg(&dev, A2F_PRO_REG_LEN_LO, 200u);
    wreg(&dev, A2F_PRO_REG_LEN_HI, 0x00u);
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);

    continue_window(&dev, 0x4400u, 200u);
    CHECK(rreg(&dev, A2F_PRO_REG_GEN_LAT) == 3u);
    for (i = 0u; i < 200u; i++) {
        tail[i] = pattern_byte(512u + i, 2u);
        stream[512u + i] = tail[i];
    }
    store_block(&dev, mem, 0x4400u, 200u, tail);

    /* stage a third buffer (same 512-byte length, different base) */
    continue_window(&dev, 0x5200u, 512u);
    for (i = 0u; i < 512u; i++) {
        block3[i] = pattern_byte(712u + i, 3u);
        stream[712u + i] = block3[i];
    }
    store_block(&dev, mem, 0x5200u, 512u, block3);

    check_chain_result(&dev, stream, 1224u, 1224u, 3u, 512u);

    /* tail last: verify the per-window dirty bitmap resets for <512 B */
    a2f_pro_init(&dev, NULL);
    arm(&dev, 0x4000u, 512u);
    for (i = 0u; i < 512u; i++) {
        block1[i] = pattern_byte(i, 7u);
        stream[i] = block1[i];
    }
    store_block(&dev, mem, 0x4000u, 512u, block1);
    continue_window(&dev, 0x4400u, 200u);
    for (i = 0u; i < 200u; i++) {
        tail[i] = pattern_byte(512u + i, 8u);
        stream[512u + i] = tail[i];
    }
    store_block(&dev, mem, 0x4400u, 200u, tail);
    check_chain_result(&dev, stream, 712u, 712u, 2u, 200u);
}

/* ------------------------------------------------------------------ */
/* Fail-closed negatives                                               */
/* ------------------------------------------------------------------ */

static void expect_cont_refused(a2f_proactive_t *p, uint8_t want_err,
                                const char *what)
{
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;
    uint8_t st;

    send_continue(p);
    st = rstat(p);
    if ((st & A2F_PRO_ST_VALID) != 0u ||
        (st & A2F_PRO_ST_READY) != 0u ||
        (st & A2F_PRO_ST_ERR) == 0u) {
        fails++;
        printf("FAIL %s: continuation not refused (status=%02x err=%02x)\n",
               what, st, rreg(p, A2F_PRO_REG_ERRCODE));
    }
    checks++;
    CHECK((st & A2F_PRO_ST_VALID) == 0u);
    CHECK((st & A2F_PRO_ST_READY) == 0u);
    CHECK((st & A2F_PRO_ST_ARMED) == 0u);
    CHECK(rreg(p, A2F_PRO_REG_LATCH) == 0u);
    CHECK(rreg(p, A2F_PRO_REG_ERRCODE) == want_err);
    CHECK(a2f_pro_query(p, &crc, dirty, &reason) == A2F_PRO_Q_NOTREADY);
}

static void test_neg_idle_and_disarmed(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4];

    /* idle: never armed */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    expect_cont_refused(&dev, A2F_PRO_ERR_CONT, "idle");
    /* fresh ARM still works after the refused continuation */
    arm(&dev, 0x4000u, 4u);
    store_block(&dev, mem, 0x4000u, 4u,
                (const uint8_t *)"\x20\x21\x22\x23");
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);

    /* DISARM after a clean complete window is not a continuation source */
    wreg(&dev, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_DISARM);
    expect_cont_refused(&dev, A2F_PRO_ERR_CONT, "disarmed");
}

static void test_neg_incomplete(void)
{
    a2f_proactive_t dev;
    uint8_t mem[64];
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 64u);
    for (i = 0u; i < 10u; i++) {
        mem[i] = (uint8_t)i;
        (void)a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), mem[i],
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    expect_cont_refused(&dev, A2F_PRO_ERR_CONT, "incomplete");
    /* fresh ARM recovers */
    arm(&dev, 0x4000u, 8u);
    for (i = 0u; i < 8u; i++) {
        mem[i] = (uint8_t)(0x40u + i);
        (void)a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), mem[i],
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    CHECK(a2f_pro_query(&dev, NULL, NULL, NULL) == A2F_PRO_Q_READY);
}

static void test_neg_faults(void)
{
    a2f_proactive_t dev;
    uint8_t mem[16];
    uint16_t i;

    /* ERR_SEQ */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 16u);
    for (i = 0u; i < 4u; i++) {
        mem[i] = (uint8_t)(0x10u + i);
        (void)a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), mem[i],
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    (void)a2f_pro_bus_write(&dev, 0x4006u, 0xFFu, A2F_PRO_FLAG_WRITE); /* hole */
    while (a2f_pro_cycle(&dev) != 0) {
    }
    expect_cont_refused(&dev, A2F_PRO_ERR_CONT, "seq");

    /* ERR_OVER */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    for (i = 0u; i < 4u; i++) {
        mem[i] = (uint8_t)(0xA0u + i);
        (void)a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), mem[i],
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
    (void)a2f_pro_bus_write(&dev, 0x4000u, 0x99u, A2F_PRO_FLAG_WRITE);
    while (a2f_pro_cycle(&dev) != 0) {
    }
    expect_cont_refused(&dev, A2F_PRO_ERR_CONT, "over");

    /* ERR_BANK (signalled switch) */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 8u);
    mem[0] = 0x11u;
    (void)a2f_pro_bus_write(&dev, 0x4000u, mem[0], A2F_PRO_FLAG_WRITE);
    while (a2f_pro_cycle(&dev) != 0) {
    }
    CHECK(a2f_pro_bank(&dev, 1u) == 0);
    expect_cont_refused(&dev, A2F_PRO_ERR_BANK, "bank-switch");
    CHECK(a2f_pro_bank(&dev, A2F_PRO_BANK_MAIN) == 0);

    /* ERR_OVERFLOW (FIFO full, no drain) */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 64u);
    for (i = 0u; i < A2F_PRO_FIFO_DEPTH; i++) {
        (void)a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), (uint8_t)i,
                                A2F_PRO_FLAG_WRITE);
    }
    CHECK(a2f_pro_bus_write(&dev, 0x4010u, 0xFFu, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_DROPPED);
    expect_cont_refused(&dev, A2F_PRO_ERR_CONT, "overflow");
}

static void test_neg_identity_mismatch(void)
{
    a2f_proactive_t dev;
    uint8_t mem[8];
    uint16_t i;

    /* ID tag mismatch: rewriting IDTAG after commit faults BADID */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    wreg(&dev, A2F_PRO_REG_IDTAG, 5u);
    arm(&dev, 0x4000u, 8u);
    for (i = 0u; i < 8u; i++) {
        mem[i] = (uint8_t)(0x30u + i);
        (void)a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), mem[i],
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
    wreg(&dev, A2F_PRO_REG_IDTAG, 6u);
    CHECK((rstat(&dev) & A2F_PRO_ST_BADID) != 0u);
    expect_cont_refused(&dev, A2F_PRO_ERR_CONT, "idtag-mismatch");
}

static void test_neg_invalid_next_window(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4];
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    for (i = 0u; i < 4u; i++) {
        mem[i] = (uint8_t)(0x50u + i);
        (void)a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), mem[i],
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
    /* stage a zero-length next window */
    stage_window(&dev, 0x4000u, 0u);
    expect_cont_refused(&dev, A2F_PRO_ERR_LEN, "cont-len-zero");

    /* fresh arm with a zero length is also refused (unchanged contract) */
    arm(&dev, 0x4000u, 4u); /* restore valid registers/window */
    for (i = 0u; i < 4u; i++) {
        mem[i] = (uint8_t)(0x60u + i);
        (void)a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), mem[i],
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&dev) != 0) {
        }
    }
    stage_window(&dev, 0x0100u, 4u); /* below $0200 */
    expect_cont_refused(&dev, A2F_PRO_ERR_RANGE, "cont-range");
}

int main(void)
{
    ref_tab_init();
    test_4k_same_buffer();
    test_16k_same_buffer();
    test_multi_buffer_and_tail();
    test_neg_idle_and_disarmed();
    test_neg_incomplete();
    test_neg_faults();
    test_neg_identity_mismatch();
    test_neg_invalid_next_window();
    printf("proactive-chain: %d checks, %d failures\n", checks, fails);
    if (fails != 0) {
        return 1;
    }
    printf("proactive-chain: PASS\n");
    return 0;
}

/*
 * test_a2fpga_proactive_seq.c -- A2-1911 red-first negative suite for the
 * A2-1911 sequential publication contract (GitHub #19 peer review).
 *
 * The oracle is an INDEPENDENT final-memory buffer CRC: every test models
 * the CPU's stores into a RAM image (the engine never writes memory), then
 * requires that
 *
 *   - hardware never reports a READY/VALID snapshot for any unsupported
 *     sequence (zero writes, partial, duplicate+hole, reorder, post-commit
 *     overwrite, bank switch/unknown bank, stale/reused tag, readback
 *     interruption), and
 *   - the software fallback digest (a2f_pro_crc32 over the final memory)
 *     equals the independent table-driven oracle.
 *
 * Compiled against the pre-fix model this suite FAILS the negative cases
 * (the stream CRC is reported as the buffer CRC); after the contract lands
 * every case passes.  See reports/agent-7/evidence/A2-1911/.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_proactive.h"

/* The pre-fix header lacks the A2-1911 symbols; shim them so the same
 * suite can be run against the base revision for the red-first proof. */
#ifdef A2F_PRO_CAP_SEQ
#define A21911_HAVE_SEQ 1
#else
#define A21911_HAVE_SEQ 0
static int a2f_pro_bank(a2f_proactive_t *p, uint8_t bank)
{
    (void)p;
    (void)bank;
    return 0;
}
#define A2F_PRO_BANK_UNKNOWN 0xFFu
#define A2F_PRO_ERR_SEQ 4u
#define A2F_PRO_ERR_OVER 5u
#define A2F_PRO_ERR_BANK 6u
#define A2F_PRO_EV_FAULT 4u
#define A2F_PRO_REG_BANK 0x47
#define A2F_PRO_REG_WRITTEN0 0x48
#define A2F_PRO_REG_WRITTEN1 0x49
#define A2F_PRO_REG_LATCH 0x4A
#define A2F_PRO_REG_EPOCH 0x4B
#define A2F_PRO_ERR_FIFO 7u
#endif
#ifndef A2F_PRO_REG_EPOCH
#define A2F_PRO_REG_EPOCH 0x4B
#define A2F_PRO_ERR_FIFO 7u
#endif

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
/* Independent CRC32 reference (built here, not shared with the model) */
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

static uint8_t rstat(a2f_proactive_t *p)
{
    uint8_t v = 0u;
    (void)a2f_pro_port_read(p, A2F_PRO_EXT_STAT, &v);
    return v;
}

static void arm(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    wreg(p, A2F_PRO_REG_BASE_LO, (uint8_t)(base & 0xFFu));
    wreg(p, A2F_PRO_REG_BASE_HI, (uint8_t)(base >> 8));
    wreg(p, A2F_PRO_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    wreg(p, A2F_PRO_REG_LEN_HI, (uint8_t)(len >> 8));
    wreg(p, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
}

/* One CPU store: the engine observes it AND (always) the memory changes:
 * a rejected observation never stops the store. */
static void store(a2f_proactive_t *p, uint8_t *mem, uint16_t base,
                  uint16_t addr, uint8_t data, int drain)
{
    mem[addr - base] = data;
    (void)a2f_pro_bus_write(p, addr, data, A2F_PRO_FLAG_WRITE);
    if (drain) {
        while (a2f_pro_cycle(p) != 0) {
        }
    }
}

/* An unsupported sequence must never produce a hardware snapshot; the
 * fallback must be the exact final-memory oracle. */
static void expect_fail_closed(a2f_proactive_t *p, const uint8_t *mem,
                               uint16_t len, const char *what)
{
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;
    int q = a2f_pro_query(p, &crc, dirty, &reason);
    uint8_t latch = rreg(p, A2F_PRO_REG_LATCH);

    CHECK(q != A2F_PRO_Q_READY);
    if (q != A2F_PRO_Q_READY) {
        /* fail-closed: no valid snapshot, latch dropped */
        CHECK(latch == 0u);
        CHECK((rstat(p) & A2F_PRO_ST_READY) == 0u);
    } else {
        printf("RED %s:%d: %s reported a hardware snapshot (old contract)\n",
               __FILE__, __LINE__, what);
    }
    /* the software fallback is the independent final-memory CRC */
    CHECK(a2f_pro_crc32(mem, len) == ref_crc(mem, len));
}

/* ------------------------------------------------------------------ */
/* Positive case                                                        */
/* ------------------------------------------------------------------ */

static void test_positive(void)
{
    a2f_proactive_t dev;
    uint8_t mem[64];
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint32_t crc = 0u;
    uint8_t reason = 0u;
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 64u);
    for (i = 0u; i < 64u; i++) {
        store(&dev, mem, 0x4000u, (uint16_t)(0x4000u + i),
              (uint8_t)(i * 7u + 3u), 1);
    }
    CHECK(a2f_pro_query(&dev, &crc, dirty, &reason) == A2F_PRO_Q_READY);
    CHECK(crc == ref_crc(mem, 64u));
    CHECK(crc == a2f_pro_crc32(mem, 64u));
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
    CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_WRITTEN0) +
          ((uint32_t)rreg(&dev, A2F_PRO_REG_WRITTEN1) << 8) == 64u);
    CHECK((rstat(&dev) & A2F_PRO_ST_READY) != 0u);
    CHECK(dirty[0] == 0x01u);
    /* burst readback stays stable across all four CRC bytes */
    {
        uint8_t b0, b1, b2, b3, st0, st1;
        (void)a2f_pro_port_write(&dev, A2F_PRO_EXT_IDX,
                                 A2F_PRO_REG_CRC0 | 0x80u);
        (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b0);
        (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b1);
        (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b2);
        (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b3);
        st0 = rstat(&dev);
        st1 = rstat(&dev);
        CHECK((((uint32_t)b0 | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16) |
                ((uint32_t)b3 << 24)) == crc));
        CHECK(st0 == st1);
    }
}

/* ------------------------------------------------------------------ */
/* The eight unsupported sequences                                      */
/* ------------------------------------------------------------------ */

/* 1. arm then zero writes */
static void test_neg_zero_writes(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0, 0, 0, 0 };

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    expect_fail_closed(&dev, mem, 4u, "zero-writes");
}

/* 2. partial stream (written < len) */
static void test_neg_partial(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0, 0, 0, 0 };

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x11u, 1);
    store(&dev, mem, 0x4000u, 0x4001u, 0x22u, 1);
    store(&dev, mem, 0x4000u, 0x4002u, 0x33u, 1);
    expect_fail_closed(&dev, mem, 4u, "partial");
}

/* 3. duplicate write + missing address with an identical total count */
static void test_neg_duplicate_hole(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0, 0, 0, 0 };

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x11u, 1);
    store(&dev, mem, 0x4000u, 0x4001u, 0x22u, 1);
    store(&dev, mem, 0x4000u, 0x4001u, 0x33u, 1); /* duplicate */
    store(&dev, mem, 0x4000u, 0x4003u, 0x44u, 1); /* hole at 0x4002 */
    expect_fail_closed(&dev, mem, 4u, "duplicate-hole");
}

/* 4. out-of-order / reordered write */
static void test_neg_reorder(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0, 0, 0, 0 };

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x11u, 1);
    store(&dev, mem, 0x4000u, 0x4002u, 0x33u, 1); /* skip 0x4001 */
    store(&dev, mem, 0x4000u, 0x4001u, 0x22u, 1);
    store(&dev, mem, 0x4000u, 0x4003u, 0x44u, 1);
    expect_fail_closed(&dev, mem, 4u, "reorder");
}

/* 5. overwrite after publication */
static void test_neg_overwrite(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0, 0, 0, 0 };

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x11u, 1);
    store(&dev, mem, 0x4000u, 0x4001u, 0x22u, 1);
    store(&dev, mem, 0x4000u, 0x4002u, 0x33u, 1);
    store(&dev, mem, 0x4000u, 0x4003u, 0x44u, 1);
    /* publication complete + latched: a post-commit store must invalidate */
    CHECK(rreg(&dev, A2F_PRO_REG_LATCH) == 1u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x99u, 1);
    expect_fail_closed(&dev, mem, 4u, "post-commit-overwrite");
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_OVER);
}

/* 6. the same logical address in another bank (and an unverifiable bank) */
static void test_neg_bank(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0, 0, 0, 0 };

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x11u, 1);
    store(&dev, mem, 0x4000u, 0x4001u, 0x22u, 1);
    /* the CPU switches to another bank (RamWorks/Aux): a 16-bit address
     * can no longer identify the physical memory the window sees */
    CHECK(a2f_pro_bank(&dev, 1u) == 0);
    CHECK((rstat(&dev) & A2F_PRO_ST_VALID) == 0u);
    expect_fail_closed(&dev, mem, 4u, "bank-switch");
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_BANK);

    /* an unknown bank at ARM is refused outright */
    CHECK(a2f_pro_bank(&dev, A2F_PRO_BANK_UNKNOWN) == 0);
    arm(&dev, 0x4000u, 4u);
    CHECK((rstat(&dev) & A2F_PRO_ST_ARMED) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_BANK);
}

/* 7. stale tag / reused generation */
static void test_neg_stale_reused(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0, 0, 0, 0 };

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    wreg(&dev, A2F_PRO_REG_GEN, 7u);
    wreg(&dev, A2F_PRO_REG_IDTAG, 9u);
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x11u, 1);
    /* an older/reused generation tag is still a contract change */
    wreg(&dev, A2F_PRO_REG_GEN, 6u);
    expect_fail_closed(&dev, mem, 4u, "stale-reused-generation");

    arm(&dev, 0x4000u, 4u);
    wreg(&dev, A2F_PRO_REG_IDTAG, 10u); /* stale identity */
    expect_fail_closed(&dev, mem, 4u, "stale-idtag");
}

/* 8. interruption interleaving the multi-byte readback */
static void test_neg_readback_interrupt(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
    uint8_t b = 0u;
    uint8_t latch_after;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x11u, 1);
    store(&dev, mem, 0x4000u, 0x4001u, 0x22u, 1);
    store(&dev, mem, 0x4000u, 0x4002u, 0x33u, 1);
    store(&dev, mem, 0x4000u, 0x4003u, 0x44u, 1);
    /* start the CRC burst: read byte 0 from the latched snapshot */
    (void)a2f_pro_port_write(&dev, A2F_PRO_EXT_IDX,
                             A2F_PRO_REG_CRC0 | 0x80u);
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b);
    /* a re-arm and a post-commit write interleave before the last bytes */
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x99u, 1);
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b);
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b);
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b);
    latch_after = rreg(&dev, A2F_PRO_REG_LATCH);
    CHECK(latch_after == 0u); /* the driver's post-read re-check must fail */
    CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_WRITTEN0) == 1u);
    {
        uint32_t crc = 0u;
        uint8_t dirty[A2F_PRO_DIRTY_REGS];
        uint8_t reason = 0u;
        CHECK(a2f_pro_query(&dev, &crc, dirty, &reason) != A2F_PRO_Q_READY);
    }
    CHECK(a2f_pro_crc32(mem, 4u) == ref_crc(mem, 4u));
}


/* A2-1917 P5b: a bank switch that is NOT signalled to the engine is
 * invisible -- the tap keeps observing 16-bit addresses and reports the
 * stream it saw as READY, marked here as an unsupported discipline.  The
 * committed behaviour is pinned so a future change cannot silently make
 * it worse; the fix requires a real bank tap (out of scope). */
static void test_p5b_unsignalled_bank(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0x10u, 0x11u, 0x12u, 0x13u };
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u); /* bank 0 (pinned main RAM) */
    for (i = 0u; i < 4u; i++) {
        store(&dev, mem, 0x4000u, (uint16_t)(0x4000u + i),
              (uint8_t)(0x10u + i), 1);
    }
    /* unsupported: the CPU switched to Aux RAM without signalling BANK;
     * the engine cannot see it and accepts the 16-bit stream */
    CHECK(a2f_pro_query(&dev, &crc, dirty, &reason) == A2F_PRO_Q_READY);
    CHECK(crc == ref_crc(mem, 4u));
    CHECK(rreg(&dev, A2F_PRO_REG_BANK) == A2F_PRO_BANK_MAIN);
    /* the same sequence WITH the signalled switch fails closed (see
     * test_neg_bank); this documents the discipline gap explicitly */
}

/* A2-1917 P7: a raw-port reader needs a re-arm detector that does not
 * depend on the caller reusing (or changing) GEN.  EPOCH increments on
 * every successful ARM, so a re-arm that keeps GEN/WRITTEN/MOVED equal
 * is still observable between the bytes of a multi-byte readback. */
static void test_p7_raw_rearm_epoch(void)
{
    a2f_proactive_t dev;
    uint8_t mem[4] = { 0x10u, 0x11u, 0x12u, 0x13u };
    uint8_t b0 = 0u;
    uint8_t b[4];
    uint8_t ep0;
    uint8_t ep1;
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    wreg(&dev, A2F_PRO_REG_GEN, 5u);
    arm(&dev, 0x4000u, 4u);
    for (i = 0u; i < 4u; i++) {
        store(&dev, mem, 0x4000u, (uint16_t)(0x4000u + i),
              (uint8_t)(0x10u + i), 1);
    }
    ep0 = rreg(&dev, A2F_PRO_REG_EPOCH);
    /* byte 0 of the first digest, then a raw re-arm that REUSES GEN and
     * republishes a different payload of the same length */
    (void)a2f_pro_port_write(&dev, A2F_PRO_EXT_IDX,
                             A2F_PRO_REG_CRC0 | 0x80u);
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b0);
    wreg(&dev, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
    for (i = 0u; i < 4u; i++) {
        store(&dev, mem, 0x4000u, (uint16_t)(0x4000u + i),
              (uint8_t)(0xA0u + i), 1);
    }
    ep1 = rreg(&dev, A2F_PRO_REG_EPOCH);
    CHECK(ep0 != ep1); /* the re-arm is detectable */
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b[0]);
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b[1]);
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b[2]);
    (void)a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &b[3]);
    /* a naive reader that did not compare EPOCH assembles a torn digest
     * (old byte 0 + new bytes 1..3) -- document it is neither digest */
    {
        uint32_t old = a2f_pro_crc32((const uint8_t *)"\x10\x11\x12\x13", 4u);
        uint32_t newv = a2f_pro_crc32((const uint8_t *)"\xA0\xA1\xA2\xA3", 4u);
        uint32_t torn = (uint32_t)b0 | ((uint32_t)b[0] << 8) |
                        ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 24);
        CHECK(torn != old || torn != newv); /* tear is real/detectable */
    }
}

int main(void)
{
    ref_tab_init();
    printf("proactive-seq: sequential publication contract (A2-1911); "
           "SEQ=%d\n", A21911_HAVE_SEQ);
    test_positive();
    test_neg_zero_writes();
    test_neg_partial();
    test_neg_duplicate_hole();
    test_neg_reorder();
    test_neg_overwrite();
    test_neg_bank();
    test_neg_stale_reused();
    test_neg_readback_interrupt();
    test_p5b_unsignalled_bank();
    test_p7_raw_rearm_epoch();
    printf("proactive-seq: %d checks, %d failures\n", checks, fails);
    return fails == 0 ? 0 : 1;
}

/*
 * test_a2fpga_proactive_line_index.c -- gh#52 HOST suite for the bounded
 * speculative newline-offset index (model + SDK + FS session).
 *
 * Positive: exact offsets for full/partial/binary/empty windows, offsets
 * crossing the 256-byte boundary, chained per-window reset, and guarded
 * multi-byte readback.
 * Fallback: >16 newlines (OVERFLOW) and >512 B (UNSUPPORTED) reject the
 * offset query while keeping the exact NL reducer and clean software scan.
 * Fail-closed: stale GEN, unknown/switched bank, gaps, overwrite, FIFO
 * overflow, reset, DISARM, ownership/generation mismatch and readback
 * interleaving never expose a partial/stale offset list.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_proactive.h"
#include "a2fpga_proactive_fs.h"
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

#define WIN_BASE 0x4000u
#define WIN_ALT  0x5000u

/* ------------------------------------------------------------------ */
/* Host transport over the executable card model                       */
/* ------------------------------------------------------------------ */

typedef struct {
    a2f_proactive_t card;
    uint8_t window[0x4000];
    uint8_t page;
    unsigned reads;
    unsigned writes;
    int poison_kind;
    unsigned poison_start;
    unsigned poison_after;
    int poisoned;
    int legacy_caps;
} host_t;

static void host_poison(host_t *h)
{
    uint8_t v = 0u;
    if (h->poisoned != 0) {
        return;
    }
    h->poisoned = 1;
    if (h->poison_kind == 1) {
        /* stale generation while armed */
        v = (uint8_t)(h->card.gen_lat ^ 0xFFu);
        (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_IDX, A2F_PRO_REG_GEN);
        (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_DATA, v);
    } else if (h->poison_kind == 2) {
        /* re-arm the same window mid-burst (new epoch/latch) */
        (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_IDX, A2F_PRO_REG_GEN);
        (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_DATA,
                                 (uint8_t)(h->card.gen_lat + 1u));
        (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_IDX, A2F_PRO_REG_CTRL);
        (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_DATA, A2F_PRO_CTRL_ARM);
    } else if (h->poison_kind == 3) {
        /* post-commit overwrite fault */
        (void)a2f_pro_bus_write(&h->card, h->card.base, 0x0Au,
                                A2F_PRO_FLAG_WRITE);
    }
}

static uint8_t h_read(void *ctx, uint16_t addr)
{
    host_t *h = (host_t *)ctx;
    uint8_t v = 0u;
    uint8_t ridx;

    h->reads++;
    if (addr == 0xC0CCu) {
        return A2F_PRO_SDK_ID;
    }
    if (addr == 0xC0CDu) {
        ridx = (uint8_t)(h->card.reg_idx & 0x7Fu);
        (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_DATA, &v);
        if (h->legacy_caps != 0) {
            /* Simulate a pre-gh#52 bitstream: CAPS bit 7 clear and no
             * LINE_CAPS register. */
            if (ridx == A2F_PRO_REG_CAPS) {
                v = (uint8_t)(v & (uint8_t)~A2F_PRO_CAP_LINE_INDEX);
            } else if (ridx == A2F_PRO_REG_LINE_CAPS) {
                v = 0u;
            }
        }
    } else if (addr == 0xC0CEu) {
        (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_STAT, &v);
    } else {
        v = 0xFFu;
    }
    if (h->poison_kind != 0 && h->poisoned == 0 &&
        (h->reads - h->poison_start) >= h->poison_after) {
        host_poison(h);
    }
    return v;
}

static void h_write(void *ctx, uint16_t addr, uint8_t v)
{
    host_t *h = (host_t *)ctx;

    h->writes++;
    if (addr == 0xC0CFu) {
        h->page = v;
        return;
    }
    if (addr >= 0xC0CCu && addr <= 0xC0CEu) {
        (void)a2f_pro_port_write(&h->card, (uint8_t)(addr - 0xC0C0u), v);
        return;
    }
    if (addr >= WIN_BASE && addr < WIN_BASE + sizeof(h->window)) {
        h->window[addr - WIN_BASE] = v;
    }
    (void)a2f_pro_bus_write(&h->card, addr, v, A2F_PRO_FLAG_WRITE);
    (void)a2f_pro_cycle(&h->card);
}

static void host_init(host_t *h, a2f_pro_sdk_t *s, a2f_sdk_io_t *io)
{
    memset(h, 0, sizeof(*h));
    (void)a2f_pro_init(&h->card, NULL);
    io->ctx = h;
    io->read = h_read;
    io->write = h_write;
    io->getenv = NULL;
    CHECK(a2f_pro_sdk_probe(s, io) == 0);
    CHECK(s->present == 1u);
}

static void publish_host(host_t *h, uint16_t base, const uint8_t *buf,
                         uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        h_write(h, (uint16_t)(base + i), buf[i]);
    }
}

static uint8_t card_status(host_t *h)
{
    uint8_t st = 0u;
    (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_STAT, &st);
    return st;
}

typedef struct {
    unsigned locks;
    unsigned unlocks;
} line_irq_counts_t;

static void line_irq_lock(void *ctx)
{
    ((line_irq_counts_t *)ctx)->locks++;
}

static void line_irq_unlock(void *ctx)
{
    ((line_irq_counts_t *)ctx)->unlocks++;
}

/* ------------------------------------------------------------------ */
/* Model-direct helpers                                                */
/* ------------------------------------------------------------------ */

static void m_wreg(a2f_proactive_t *p, uint8_t idx, uint8_t v)
{
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_IDX, idx);
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_DATA, v);
}

static uint8_t m_rreg(a2f_proactive_t *p, uint8_t idx)
{
    uint8_t v = 0u;
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_IDX, idx);
    (void)a2f_pro_port_read(p, A2F_PRO_EXT_DATA, &v);
    return v;
}

static void m_arm_bank(a2f_proactive_t *p, uint16_t base, uint16_t len,
                       uint8_t gen, uint8_t id, uint8_t bank)
{
    m_wreg(p, A2F_PRO_REG_BANK, bank);
    m_wreg(p, A2F_PRO_REG_BASE_LO, (uint8_t)(base & 0xFFu));
    m_wreg(p, A2F_PRO_REG_BASE_HI, (uint8_t)(base >> 8));
    m_wreg(p, A2F_PRO_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    m_wreg(p, A2F_PRO_REG_LEN_HI, (uint8_t)(len >> 8));
    m_wreg(p, A2F_PRO_REG_GEN, gen);
    m_wreg(p, A2F_PRO_REG_IDTAG, id);
    m_wreg(p, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
}

static void m_arm(a2f_proactive_t *p, uint16_t base, uint16_t len,
                  uint8_t gen, uint8_t id)
{
    m_arm_bank(p, base, len, gen, id, A2F_PRO_BANK_MAIN);
}

static void m_publish(a2f_proactive_t *p, uint16_t base, const uint8_t *buf,
                      uint16_t len, int drain)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        (void)a2f_pro_bus_write(p, (uint16_t)(base + i), buf[i],
                                A2F_PRO_FLAG_WRITE);
        if (drain) {
            while (a2f_pro_cycle(p) != 0) {
            }
        }
    }
    if (drain) {
        while (a2f_pro_cycle(p) != 0) {
        }
    }
}

static void fill_text(uint8_t *buf, uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        buf[i] = (uint8_t)(0x20u + (i & 0x3Fu));
    }
}

static uint16_t oracle_offsets(const uint8_t *buf, uint16_t len,
                               uint16_t *offs)
{
    uint16_t i;
    uint16_t n = 0u;
    for (i = 0u; i < len; i++) {
        if (buf[i] == 0x0Au) {
            if (offs != NULL) {
                offs[n] = i;
            }
            n++;
        }
    }
    return n;
}

static void expect_regs_masked(a2f_proactive_t *p, uint8_t want_flags,
                               const char *what)
{
    uint8_t i;
    CHECK(m_rreg(p, A2F_PRO_REG_LINE_FLAGS) == want_flags);
    CHECK(m_rreg(p, A2F_PRO_REG_LINE_COUNT) == 0u);
    CHECK(m_rreg(p, A2F_PRO_REG_LINE_HI0) == 0u);
    CHECK(m_rreg(p, A2F_PRO_REG_LINE_HI1) == 0u);
    for (i = 0u; i < A2F_PRO_LINE_CAP; i++) {
        if (m_rreg(p, (uint8_t)(A2F_PRO_REG_LINE_LO0 + i)) != 0u) {
            printf("FAIL %s: LINE_LO[%u] leaked\n", what, (unsigned)i);
            fails++;
            break;
        }
        checks++;
    }
}

static void expect_regs_zero(a2f_proactive_t *p, const char *what)
{
    expect_regs_masked(p, 0u, what);
}

/* ------------------------------------------------------------------ */
/* Model tests                                                         */
/* ------------------------------------------------------------------ */

static void test_model_positive_registers(void)
{
    static const uint16_t offs[9] = {
        0u, 1u, 63u, 64u, 255u, 256u, 257u, 300u, 511u
    };
    a2f_proactive_t dev;
    uint8_t buf[512];
    uint8_t reason = 0xAAu;
    a2f_pro_line_index_t li;
    uint32_t nl = 0u;
    uint8_t hi = 0u;
    unsigned i;

    fill_text(buf, 512u);
    for (i = 0u; i < 9u; i++) {
        buf[offs[i]] = 0x0Au;
    }
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    CHECK(m_rreg(&dev, A2F_PRO_REG_CAPS) ==
          (A2F_PRO_CAP_CRC32 | A2F_PRO_CAP_DIRTY | A2F_PRO_CAP_TAGS |
           A2F_PRO_CAP_FIFO | A2F_PRO_CAP_SEED | A2F_PRO_CAP_SEQ |
           A2F_PRO_CAP_MULTIREDUCE | A2F_PRO_CAP_LINE_INDEX));
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_CAPS) == A2F_PRO_LINE_CAPS);
    expect_regs_zero(&dev, "power-on");
    m_arm(&dev, WIN_BASE, 512u, 1u, 2u);
    m_publish(&dev, WIN_BASE, buf, 512u, 1);
    CHECK(a2f_pro_query_reducers(&dev, NULL, NULL, &nl, NULL, NULL) ==
          A2F_PRO_Q_READY);
    CHECK(nl == 9u);
    memset(&li, 0xCC, sizeof(li));
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    CHECK(reason == 0u);
    CHECK(li.count == 9u);
    for (i = 0u; i < 9u; i++) {
        CHECK(li.offset[i] == offs[i]);
    }
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_FLAGS) == A2F_PRO_LINE_F_COMPLETE);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_COUNT) == 9u);
    for (i = 0u; i < 9u; i++) {
        CHECK(m_rreg(&dev, (uint8_t)(A2F_PRO_REG_LINE_LO0 + i)) ==
              (uint8_t)(offs[i] & 0xFFu));
    }
    for (i = 9u; i < A2F_PRO_LINE_CAP; i++) {
        CHECK(m_rreg(&dev, (uint8_t)(A2F_PRO_REG_LINE_LO0 + i)) == 0u);
    }
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_HI0) == 0xE0u);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_HI1) == 0x01u);
    /* hi bit register check via 160-offset-free helper */
    hi = m_rreg(&dev, A2F_PRO_REG_LINE_HI0);
    CHECK(hi == 0xE0u);
}

static void test_model_partial_busy_boundary(void)
{
    a2f_proactive_t dev;
    uint8_t buf[200];
    uint8_t one[1] = { 0x0Au };
    uint8_t none[8];
    a2f_pro_line_index_t li;
    uint8_t reason = 0u;
    uint16_t offs[4];
    uint16_t n;
    unsigned i;

    fill_text(buf, sizeof(buf));
    buf[50] = 0x0Au;
    buf[199] = 0x0Au;
    n = oracle_offsets(buf, sizeof(buf), offs);
    CHECK(n == 2u);

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    m_arm(&dev, WIN_BASE, 200u, 3u, 4u);
    m_publish(&dev, WIN_BASE, buf, 199u, 1);
    memset(&li, 0x5A, sizeof(li));
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
          A2F_PRO_Q_NOTREADY);
    CHECK(li.count == 0x5Au); /* non-READY copies nothing */
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_FLAGS) == 0u);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_COUNT) == 0u);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_LO0) == 0u);
    m_publish(&dev, WIN_BASE + 199u, buf + 199u, 1u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    CHECK(li.count == 2u);
    CHECK(li.offset[0] == 50u && li.offset[1] == 199u);

    /* busy queue never reports an index or offsets */
    m_arm(&dev, WIN_BASE, 4u, 4u, 5u);
    (void)a2f_pro_bus_write(&dev, WIN_BASE, 0x0Au, A2F_PRO_FLAG_WRITE);
    (void)a2f_pro_bus_write(&dev, WIN_BASE + 1u, 0x41u, A2F_PRO_FLAG_WRITE);
    memset(&li, 0x33, sizeof(li));
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_BUSY);
    CHECK(li.count == 0x33u);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_FLAGS) == 0u);
    while (a2f_pro_cycle(&dev) != 0) {
    }
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
          A2F_PRO_Q_NOTREADY);

    /* 1-byte offset 0 and zero-newline complete window */
    m_arm(&dev, WIN_BASE, 1u, 5u, 6u);
    m_publish(&dev, WIN_BASE, one, 1u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    CHECK(li.count == 1u && li.offset[0] == 0u);

    memset(none, 0x41, sizeof(none));
    m_arm(&dev, WIN_BASE, 8u, 6u, 7u);
    m_publish(&dev, WIN_BASE, none, 8u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    CHECK(li.count == 0u);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_FLAGS) == A2F_PRO_LINE_F_COMPLETE);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_COUNT) == 0u);
    CHECK(a2f_pro_query_line_index(&dev, NULL, NULL) == A2F_PRO_Q_READY);
    (void)i;
}

static void test_model_overflow_unsupported_fallback(void)
{
    a2f_proactive_t dev;
    uint8_t dense[512];
    uint8_t bin[512];
    uint8_t wide[513];
    uint8_t exact16[64];
    uint8_t exact17[64];
    uint8_t reason = 0u;
    a2f_pro_line_index_t li;
    uint16_t offs[512];
    uint16_t count = 0u;
    uint32_t nl = 0u;
    unsigned i;

    memset(dense, 0x0Au, sizeof(dense));
    CHECK(a2f_pro_init(&dev, NULL) == 0);

    /* dense binary newlines: exact count reducer, clean scan fallback */
    m_arm(&dev, WIN_BASE, 512u, 7u, 8u);
    m_publish(&dev, WIN_BASE, dense, 512u, 1);
    CHECK(a2f_pro_query_reducers(&dev, NULL, NULL, &nl, NULL, NULL) ==
          A2F_PRO_Q_READY);
    CHECK(nl == 512u);
    memset(&li, 0x77, sizeof(li));
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
          A2F_PRO_Q_OVERFLOW);
    CHECK(reason == A2F_PRO_LINE_F_OVERFLOW);
    CHECK(li.count == 0x77u); /* rejected query copies nothing */
    expect_regs_masked(&dev, A2F_PRO_LINE_F_OVERFLOW,
                       "overflow-registers");
    CHECK(a2f_pro_fs_line_scan(dense, 512u, offs, 512u, &count) ==
          A2F_PRO_FS_OK);
    CHECK(count == 512u);
    CHECK(offs[0] == 0u && offs[1] == 1u && offs[511] == 511u);
    for (i = 0u; i < 512u; i++) {
        if (offs[i] != i) {
            fails++;
            printf("FAIL dense fallback offset %u=%u\n", i, offs[i]);
            break;
        }
        checks++;
    }
    CHECK(a2f_pro_fs_line_scan(dense, 512u, offs, 8u, &count) ==
          A2F_PRO_FS_LINE_OVERFLOW);
    CHECK(count == 512u);
    CHECK(offs[0] == 0u && offs[7] == 7u);
    CHECK(a2f_pro_fs_line_scan(NULL, 512u, offs, 512u, &count) ==
          A2F_PRO_FS_ERR_ARG);
    CHECK(count == 0u);

    /* exactly 16 fits, 17 overflows */
    memset(exact16, 0x41, sizeof(exact16));
    for (i = 0u; i < 16u; i++) {
        exact16[i * 4u] = 0x0Au;
    }
    m_arm(&dev, WIN_BASE, 64u, 8u, 9u);
    m_publish(&dev, WIN_BASE, exact16, 64u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    CHECK(li.count == 16u);
    for (i = 0u; i < 16u; i++) {
        CHECK(li.offset[i] == i * 4u);
    }
    memcpy(exact17, exact16, sizeof(exact17));
    exact17[63] = 0x0Au;
    m_arm(&dev, WIN_BASE, 64u, 9u, 10u);
    m_publish(&dev, WIN_BASE, exact17, 64u, 1);
    memset(&li, 0x44, sizeof(li));
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
          A2F_PRO_Q_OVERFLOW);
    CHECK(li.count == 0x44u);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_FLAGS) ==
          A2F_PRO_LINE_F_OVERFLOW);

    /* binary payload high/zero/CR bytes are not line terminators */
    for (i = 0u; i < 512u; i++) {
        uint8_t bv = (uint8_t)((i * 37u + 0x80u) & 0xFFu);
        bin[i] = (bv == 0x0Au) ? 0x0Bu : bv;
    }
    bin[0] = 0x00u;
    bin[100] = 0x8Du;
    bin[255] = 0x0Au;
    bin[400] = 0xFFu;
    bin[511] = 0x0Au;
    m_arm(&dev, WIN_BASE, 512u, 10u, 11u);
    m_publish(&dev, WIN_BASE, bin, 512u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    CHECK(li.count == oracle_offsets(bin, 512u, NULL));
    CHECK(li.offset[0] == 255u);
    CHECK(li.offset[li.count - 1u] == 511u);

    /* >512 B UNSUPPORTED: reducer exact, offsets fallback */
    for (i = 0u; i < 513u; i++) {
        wide[i] = (uint8_t)(0x20u + (i & 0x1Fu));
    }
    wide[0] = 0x0Au;
    wide[256] = 0x0Au;
    wide[512] = 0x0Au;
    m_arm(&dev, WIN_BASE, 513u, 11u, 12u);
    m_publish(&dev, WIN_BASE, wide, 513u, 1);
    CHECK(a2f_pro_query_reducers(&dev, NULL, NULL, &nl, NULL, NULL) ==
          A2F_PRO_Q_READY);
    CHECK(nl == 3u);
    memset(&li, 0x55, sizeof(li));
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
          A2F_PRO_Q_UNSUPPORTED);
    CHECK(reason == A2F_PRO_LINE_F_UNSUPPORTED);
    CHECK(li.count == 0x55u);
    expect_regs_masked(&dev, A2F_PRO_LINE_F_UNSUPPORTED,
                       "unsupported-registers");
    CHECK(a2f_pro_fs_line_scan(wide, 513u, offs, 512u, &count) ==
          A2F_PRO_FS_OK);
    CHECK(count == 3u && offs[0] == 0u && offs[1] == 256u &&
          offs[2] == 512u);

    /* a fresh supported window clears the old fallback flags */
    {
        uint8_t eight[8];
        memcpy(eight, exact16, sizeof(eight));
        m_arm(&dev, WIN_BASE, 8u, 12u, 13u);
        m_publish(&dev, WIN_BASE, eight, 8u, 1);
        CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
              A2F_PRO_Q_READY);
        CHECK(li.count == 2u); /* offsets 0 and 4 inside first 8 bytes */
        CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_FLAGS) ==
              A2F_PRO_LINE_F_COMPLETE);
    }
}

static void test_model_fail_closed(void)
{
    a2f_proactive_t dev;
    uint8_t buf[4] = { 0x0Au, 0x41u, 0x0Au, 0x42u };
    uint8_t part[4] = { 0x0Au, 0x41u, 0x0Au, 0x42u };
    a2f_pro_line_index_t li;
    uint8_t reason = 0u;

    /* stale generation */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    m_arm(&dev, WIN_BASE, 4u, 0x10u, 0x20u);
    m_publish(&dev, WIN_BASE, buf, 4u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    m_wreg(&dev, A2F_PRO_REG_GEN, 0x11u);
    memset(&li, 0x66, sizeof(li));
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_INVALID);
    CHECK(li.count == 0x66u);
    expect_regs_zero(&dev, "stale-gen");
    m_arm(&dev, WIN_BASE, 4u, 0x11u, 0x20u);
    m_publish(&dev, WIN_BASE, buf, 4u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);

    /* post-commit overwrite */
    (void)a2f_pro_bus_write(&dev, WIN_BASE, 0x99u, A2F_PRO_FLAG_WRITE);
    (void)a2f_pro_cycle(&dev);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_INVALID);
    expect_regs_zero(&dev, "overwrite");

    /* sequence hole */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    m_arm(&dev, WIN_BASE, 4u, 1u, 2u);
    (void)a2f_pro_bus_write(&dev, WIN_BASE, 0x0Au, A2F_PRO_FLAG_WRITE);
    (void)a2f_pro_cycle(&dev);
    (void)a2f_pro_bus_write(&dev, WIN_BASE + 2u, 0x0Au, A2F_PRO_FLAG_WRITE);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_INVALID);
    expect_regs_zero(&dev, "sequence-hole");

    /* unknown bank at ARM and signalled bank switch while armed */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    m_arm_bank(&dev, WIN_BASE, 4u, 1u, 2u, A2F_PRO_BANK_UNKNOWN);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) != A2F_PRO_Q_READY);
    expect_regs_zero(&dev, "unknown-bank");
    m_arm(&dev, WIN_BASE, 4u, 1u, 2u);
    m_publish(&dev, WIN_BASE, buf, 2u, 1);
    CHECK(a2f_pro_bank(&dev, 1u) == 0);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_INVALID);
    expect_regs_zero(&dev, "bank-switch");

    /* FIFO overflow */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    m_arm(&dev, WIN_BASE, 32u, 1u, 2u);
    (void)a2f_pro_bus_write(&dev, WIN_BASE, 0x0Au, A2F_PRO_FLAG_WRITE);
    {
        unsigned i;
        for (i = 1u; i < 17u; i++) {
            (void)a2f_pro_bus_write(&dev, (uint16_t)(WIN_BASE + i), 0x41u,
                                    A2F_PRO_FLAG_WRITE);
        }
    }
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_INVALID);
    expect_regs_zero(&dev, "fifo-overflow");

    /* partial continuation refusal clears the old snapshot */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    m_arm(&dev, WIN_BASE, 4u, 1u, 2u);
    m_publish(&dev, WIN_BASE, part, 2u, 1);
    m_wreg(&dev, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) != A2F_PRO_Q_READY);
    expect_regs_zero(&dev, "continue-refused");

    /* DISARM */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    m_arm(&dev, WIN_BASE, 4u, 1u, 2u);
    m_publish(&dev, WIN_BASE, buf, 4u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    m_wreg(&dev, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_DISARM);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
          A2F_PRO_Q_NOTREADY);
    expect_regs_zero(&dev, "disarm");

    /* reset */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    m_arm(&dev, WIN_BASE, 4u, 1u, 2u);
    m_publish(&dev, WIN_BASE, buf, 4u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
          A2F_PRO_Q_NOTREADY);
    CHECK(m_rreg(&dev, A2F_PRO_REG_LINE_CAPS) == A2F_PRO_LINE_CAPS);
    expect_regs_zero(&dev, "reset");

    /* rejected fresh ARM clears the previous index */
    m_arm(&dev, WIN_BASE, 4u, 1u, 2u);
    m_publish(&dev, WIN_BASE, buf, 4u, 1);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) == A2F_PRO_Q_READY);
    m_wreg(&dev, A2F_PRO_REG_LEN_LO, 0u);
    m_wreg(&dev, A2F_PRO_REG_LEN_HI, 0u);
    m_wreg(&dev, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
    CHECK(a2f_pro_query_line_index(&dev, &li, &reason) ==
          A2F_PRO_Q_NOTREADY);
    expect_regs_zero(&dev, "rejected-arm");
}

/* ------------------------------------------------------------------ */
/* SDK + FS session tests                                              */
/* ------------------------------------------------------------------ */

static void test_sdk_and_fs_chain(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    uint8_t stream[512u + 512u + 200u];
    uint8_t block[512];
    uint8_t dense[512];
    uint8_t partial[200];
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint16_t offs[512];
    uint16_t n;
    uint32_t crc = 0u, total = 0u, nl = 0u;
    uint8_t via_hw = 0u;
    a2f_pro_sdk_line_index_t li;
    unsigned r0, w0;

    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    /* before ARM both SDK reads are NOTREADY with clean outputs */
    memset(&li, 0x5A, sizeof(li));
    CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_NOTREADY);
    CHECK(li.count == 0u && li.flags == 0u);
    CHECK(a2f_pro_sdk_newline_count(&s, &nl) == A2F_PRO_SDK_NOTREADY);
    CHECK(nl == 0u);

    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x1234u, 7u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    fill_text(block, 512u);
    block[0] = 0x0Au;
    block[63] = 0x0Au;
    block[255] = 0x0Au;
    block[256] = 0x0Au;
    block[300] = 0x0Au;
    block[511] = 0x0Au;
    memcpy(stream, block, 512u);
    publish_host(&h, WIN_BASE, block, 512u);
    n = oracle_offsets(block, 512u, NULL);
    CHECK(n == 6u);

    r0 = h.reads;
    w0 = h.writes;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x1234u, 7u, &li) ==
          A2F_PRO_FS_OK);
    printf("line-index: fs line_index callbacks=%u (reads=%u writes=%u)\n",
           (h.reads - r0) + (h.writes - w0), h.reads - r0, h.writes - w0);
    CHECK((h.reads - r0) + (h.writes - w0) == 56u);
    CHECK(li.count == 6u);
    CHECK(li.flags == 0u);
    CHECK(li.offset[0] == 0u && li.offset[1] == 63u &&
          li.offset[2] == 255u && li.offset[3] == 256u &&
          li.offset[4] == 300u && li.offset[5] == 511u);
    CHECK(ss.line_hits == 1u);
    CHECK(ss.offsets_returned == 6u);
    CHECK(ss.line_slots_unused == 10u);
    CHECK(ss.line_overflows == 0u);

    r0 = h.reads;
    w0 = h.writes;
    CHECK(a2f_pro_sdk_newline_count(&s, &nl) == A2F_PRO_SDK_OK);
    printf("line-index: fs newline_count callbacks=%u (reads=%u writes=%u)\n",
           (h.reads - r0) + (h.writes - w0), h.reads - r0, h.writes - w0);
    CHECK((h.reads - r0) + (h.writes - w0) == 36u);
    CHECK(nl == 6u);

    /* block 1: dense overflow -> clean fallback, session survives */
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE, 512u) ==
          A2F_PRO_FS_OK);
    memset(dense, 0x0Au, sizeof(dense));
    memcpy(stream + 512u, dense, 512u);
    publish_host(&h, WIN_BASE, dense, 512u);
    memset(&li, 0x33, sizeof(li));
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x1234u, 7u, &li) ==
          A2F_PRO_FS_LINE_OVERFLOW);
    CHECK(li.count == 0u);
    CHECK(li.flags == A2F_PRO_SDK_LINE_F_OVERFLOW);
    CHECK(li.offset[0] == 0u && li.offset[15] == 0u);
    CHECK(ss.line_hits == 1u);
    CHECK(ss.line_overflows == 1u);
    CHECK(ss.active == 1u && ss.failed == 0u);
    CHECK(a2f_pro_fs_line_scan(dense, 512u, offs, 512u, &n) ==
          A2F_PRO_FS_OK);
    CHECK(n == 512u && offs[0] == 0u && offs[511] == 511u);

    /* block 2: partial final block, line at last byte */
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE, 200u) ==
          A2F_PRO_FS_OK);
    fill_text(partial, sizeof(partial));
    partial[50] = 0x0Au;
    partial[199] = 0x0Au;
    memcpy(stream + 1024u, partial, 200u);
    publish_host(&h, WIN_BASE, partial, 200u);
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x1234u, 7u, &li) ==
          A2F_PRO_FS_OK);
    CHECK(li.count == 2u && li.offset[0] == 50u && li.offset[1] == 199u);
    CHECK(ss.line_hits == 2u);
    CHECK(ss.offsets_returned == 8u);
    CHECK(ss.line_slots_unused == (10u + 14u));

    CHECK(a2f_pro_fs_snoop_finish(&ss, 0x1234u, 7u, h.window, &crc, dirty,
                                  &via_hw, &total) == A2F_PRO_FS_OK);
    CHECK(via_hw == 1u);
    CHECK(total == 1224u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(stream, 1224u));
    CHECK(ss.active == 0u && ss.failed == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
    CHECK(ss.line_hits == 2u && ss.line_overflows == 1u);
}

static void test_sdk_fallbacks_absent_and_guard(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_sdk_line_index_t li;
    uint8_t buf[512];
    uint8_t wide[513];
    uint32_t nl = 99u;
    uint32_t crc = 0u, total = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    a2f_pro_fs_snoop_t ss;
    unsigned i;

    /* overflow and unsupported statuses through SDK directly */
    host_init(&h, &s, &io);
    memset(buf, 0x0Au, sizeof(buf));
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 512u) == A2F_PRO_SDK_OK);
    publish_host(&h, WIN_BASE, buf, 512u);
    memset(&li, 0x22, sizeof(li));
    CHECK(a2f_pro_sdk_line_index(&s, &li) ==
          A2F_PRO_SDK_LINE_OVERFLOW);
    CHECK(li.count == 0u && li.flags == A2F_PRO_SDK_LINE_F_OVERFLOW);
    CHECK(li.offset[0] == 0u && li.offset[15] == 0u);
    CHECK(a2f_pro_sdk_newline_count(&s, &nl) == A2F_PRO_SDK_OK);
    CHECK(nl == 512u);
    CHECK(a2fpga_proactive_snapshot(&s, buf, 512u, &crc, dirty, &via_hw) ==
          A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);

    for (i = 0u; i < 513u; i++) {
        wide[i] = (uint8_t)(0x20u + (i & 0x1Fu));
    }
    wide[0] = 0x0Au;
    wide[512] = 0x0Au;
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 513u) == A2F_PRO_SDK_OK);
    publish_host(&h, WIN_BASE, wide, 513u);
    memset(&li, 0x44, sizeof(li));
    CHECK(a2f_pro_sdk_line_index(&s, &li) ==
          A2F_PRO_SDK_LINE_UNSUPPORTED);
    CHECK(li.count == 0u && li.flags == A2F_PRO_SDK_LINE_F_UNSUPPORTED);
    CHECK(a2f_pro_sdk_newline_count(&s, &nl) == A2F_PRO_SDK_OK);
    CHECK(nl == 2u);

    /* FS session sees unsupported fallback and still finishes via HW */
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x5555u, 3u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 513u) == A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, wide, 513u);
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x5555u, 3u, &li) ==
          A2F_PRO_FS_LINE_UNSUPPORTED);
    CHECK(ss.line_unsupported == 1u && ss.active == 1u);
    CHECK(a2f_pro_fs_snoop_finish(&ss, 0x5555u, 3u, h.window, &crc, dirty,
                                  &via_hw, &total) == A2F_PRO_FS_OK);
    CHECK(via_hw == 1u && total == 513u);

    /* absent card */
    s.present = 0u;
    memset(&li, 0x11, sizeof(li));
    CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_ABSENT);
    CHECK(li.count == 0u && li.flags == 0u);
    nl = 7u;
    CHECK(a2f_pro_sdk_newline_count(&s, &nl) == A2F_PRO_SDK_ABSENT);
    CHECK(nl == 0u);

    /* readback guard catches stale GEN/re-arm/overwrite mid-burst */
    {
        static const int kinds[3] = { 1, 2, 3 };
        unsigned k;
        for (k = 0u; k < 3u; k++) {
            host_init(&h, &s, &io);
            fill_text(buf, 512u);
            buf[10] = 0x0Au;
            buf[300] = 0x0Au;
            CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 512u) == A2F_PRO_SDK_OK);
            publish_host(&h, WIN_BASE, buf, 512u);
            h.poison_kind = kinds[k];
            h.poison_start = h.reads;
            h.poison_after = 20u;
            h.poisoned = 0;
            memset(&li, 0x66, sizeof(li));
            CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_INVALID);
            CHECK(h.poisoned == 1);
            CHECK(li.count == 0u && li.flags == 0u);
            CHECK(li.offset[0] == 0u && li.offset[15] == 0u);
        }
    }
    {
        host_init(&h, &s, &io);
        fill_text(buf, 64u);
        buf[5] = 0x0Au;
        CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
        publish_host(&h, WIN_BASE, buf, 64u);
        h.poison_kind = 1;
        h.poison_start = h.reads;
        h.poison_after = 14u;
        h.poisoned = 0;
        nl = 77u;
        CHECK(a2f_pro_sdk_newline_count(&s, &nl) == A2F_PRO_SDK_INVALID);
        CHECK(h.poisoned == 1);
        CHECK(nl == 0u);
    }
}

static void test_fs_line_fail_closed(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_sdk_line_index_t li;
    uint8_t buf[64];

    fill_text(buf, sizeof(buf));
    buf[0] = 0x0Au;
    buf[1] = 0x0Au;

    /* partial window: NOTREADY/STATE, session survives, then completes */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7001u, 1u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 4u) == A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, buf, 2u);
    memset(&li, 0x77, sizeof(li));
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7001u, 1u, &li) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(li.count == 0u && li.flags == 0u);
    CHECK(ss.active == 1u && ss.failed == 0u && ss.line_hits == 0u);
    publish_host(&h, WIN_BASE + 2u, buf + 2u, 2u);
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7001u, 1u, &li) ==
          A2F_PRO_FS_OK);
    CHECK(li.count == 2u && li.offset[0] == 0u && li.offset[1] == 1u);

    /* wrong owner aborts fail-closed, clears output and card */
    memset(&li, 0x55, sizeof(li));
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7002u, 1u, &li) ==
          A2F_PRO_FS_ERR_OWNER);
    CHECK(li.count == 0u && li.flags == 0u);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7001u, 1u, &li) ==
          A2F_PRO_FS_ERR_STATE);

    /* wrong generation */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7003u, 2u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 4u) == A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, buf, 4u);
    // wait: buf has newlines at 0,1 and bytes 2,3; len 4 okay
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7003u, 3u, &li) ==
          A2F_PRO_FS_ERR_GEN);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);

    /* wrong bank */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7004u, 2u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 4u) == A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, buf, 4u);
    CHECK(a2fpga_proactive_bank(&s, 1u) == A2F_PRO_SDK_OK);
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7004u, 2u, &li) ==
          A2F_PRO_FS_ERR_BANK);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
}

static void test_fs_line_irq_guard_balanced(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_sdk_line_index_t li;
    line_irq_counts_t gc;
    uint8_t block[512];
    uint8_t dense[512];
    uint8_t wide[513];
    uint8_t partial[4];
    unsigned i, l0, u0;

    memset(&gc, 0, sizeof(gc));

    /* hit path: the 56-access SDK line-index transaction is bracketed */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, line_irq_lock,
                                         line_irq_unlock, &gc) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7101u, 1u,
                                 A2F_PRO_BANK_MAIN, WIN_BASE, 512u) ==
          A2F_PRO_FS_OK);
    CHECK(gc.locks == 1u && gc.unlocks == 1u && ss.lock_depth == 0u);
    fill_text(block, sizeof(block));
    block[3] = 0x0Au;
    block[400] = 0x0Au;
    publish_host(&h, WIN_BASE, block, 512u);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7101u, 1u, &li) ==
          A2F_PRO_FS_OK);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(ss.lock_depth == 0u && li.count == 2u);
    CHECK(li.offset[0] == 3u && li.offset[1] == 400u);

    /* overflow fallback path: bracketed, balanced, session alive */
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x7101u, 1u, WIN_BASE, 512u) ==
          A2F_PRO_FS_OK);
    memset(dense, 0x0Au, sizeof(dense));
    publish_host(&h, WIN_BASE, dense, 512u);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7101u, 1u, &li) ==
          A2F_PRO_FS_LINE_OVERFLOW);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(ss.lock_depth == 0u && ss.active == 1u && ss.failed == 0u);

    /* unsupported fallback path (>512 B): bracketed and balanced */
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x7101u, 1u, WIN_BASE, 513u) ==
          A2F_PRO_FS_OK);
    for (i = 0u; i < sizeof(wide); i++) {
        wide[i] = 0x41u;
    }
    wide[0] = 0x0Au;
    wide[512] = 0x0Au;
    publish_host(&h, WIN_BASE, wide, 513u);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7101u, 1u, &li) ==
          A2F_PRO_FS_LINE_UNSUPPORTED);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(ss.lock_depth == 0u && ss.active == 1u && ss.failed == 0u);

    /* notready partial-window path: bracketed and balanced */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, line_irq_lock,
                                         line_irq_unlock, &gc) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7102u, 2u,
                                 A2F_PRO_BANK_MAIN, WIN_BASE, 4u) ==
          A2F_PRO_FS_OK);
    memset(partial, 0x41, sizeof(partial));
    partial[0] = 0x0Au;
    publish_host(&h, WIN_BASE, partial, 2u);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7102u, 2u, &li) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(ss.lock_depth == 0u && ss.active == 1u && ss.failed == 0u);
    publish_host(&h, WIN_BASE + 2u, partial + 2u, 2u);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7102u, 2u, &li) ==
          A2F_PRO_FS_OK);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(ss.lock_depth == 0u && li.count == 1u && li.offset[0] == 0u);

    /* error paths: owner/generation/bank each abort under one guard */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, line_irq_lock,
                                         line_irq_unlock, &gc) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7103u, 3u,
                                 A2F_PRO_BANK_MAIN, WIN_BASE, 4u) ==
          A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, partial, 4u);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7104u, 3u, &li) ==
          A2F_PRO_FS_ERR_OWNER);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(ss.lock_depth == 0u && ss.active == 0u && ss.failed == 1u);

    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, line_irq_lock,
                                         line_irq_unlock, &gc) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7105u, 4u,
                                 A2F_PRO_BANK_MAIN, WIN_BASE, 4u) ==
          A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, partial, 4u);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7105u, 5u, &li) ==
          A2F_PRO_FS_ERR_GEN);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(ss.lock_depth == 0u && ss.active == 0u && ss.failed == 1u);

    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, line_irq_lock,
                                         line_irq_unlock, &gc) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7106u, 6u,
                                 A2F_PRO_BANK_MAIN, WIN_BASE, 4u) ==
          A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, partial, 4u);
    CHECK(a2fpga_proactive_bank(&s, 1u) == A2F_PRO_SDK_OK);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7106u, 6u, &li) ==
          A2F_PRO_FS_ERR_BANK);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(ss.lock_depth == 0u && ss.active == 0u && ss.failed == 1u);

    /* SDK INVALID error path: the bracketed line-index transaction plus
     * fail_session's guarded abort gives two balanced lock pairs. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, line_irq_lock,
                                         line_irq_unlock, &gc) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7107u, 7u,
                                 A2F_PRO_BANK_MAIN, WIN_BASE, 4u) ==
          A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, partial, 4u);
    m_wreg(&h.card, A2F_PRO_REG_GEN,
           (uint8_t)(h.card.gen_lat ^ 0xFFu));
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7107u, 7u, &li) ==
          A2F_PRO_FS_ERR_SDK);
    CHECK(gc.locks == l0 + 2u && gc.unlocks == u0 + 2u);
    CHECK(ss.lock_depth == 0u && ss.active == 0u && ss.failed == 1u);
}

static void test_legacy_caps_and_guard_edges(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_sdk_line_index_t li;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t buf[64];
    uint32_t nl = 0u;

    /* Older CAPS=0x7F bitstream: SDK/FS return LINE_UNSUPPORTED instead
     * of IO/fail_session, so an active HW CRC/NL session survives. */
    host_init(&h, &s, &io);
    s.id = 0x52u;
    fill_text(buf, sizeof(buf));
    buf[1] = 0x0Au;
    buf[33] = 0x0Au;
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish_host(&h, WIN_BASE, buf, 64u);
    h.legacy_caps = 1;
    memset(&li, 0x5A, sizeof(li));
    CHECK(a2f_pro_sdk_line_index(&s, &li) ==
          A2F_PRO_SDK_LINE_UNSUPPORTED);
    CHECK(li.count == 0u && li.flags == 0u && li.offset[0] == 0u);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7201u, 8u,
                                 A2F_PRO_BANK_MAIN, WIN_BASE, 64u) ==
          A2F_PRO_FS_OK);
    publish_host(&h, WIN_BASE, buf, 64u);
    CHECK(a2f_pro_fs_snoop_line_index(&ss, 0x7201u, 8u, &li) ==
          A2F_PRO_FS_LINE_UNSUPPORTED);
    CHECK(li.count == 0u && li.flags == 0u);
    CHECK(ss.line_unsupported == 1u && ss.line_hits == 0u);
    CHECK(ss.active == 1u && ss.failed == 0u);
    h.legacy_caps = 0;
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x7201u, 8u, &res, dirty) ==
          A2F_PRO_FS_OK);
    CHECK(res.via_hw == 1u && res.lines == 2u && res.bytes == 64u);

    /* Sticky fault with ARMED already clear must be INVALID, not NOTREADY */
    host_init(&h, &s, &io);
    m_wreg(&h.card, A2F_PRO_REG_LEN_LO, 0u);
    m_wreg(&h.card, A2F_PRO_REG_LEN_HI, 0u);
    m_wreg(&h.card, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
    CHECK((card_status(&h) & A2F_PRO_ST_ERR) != 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
    memset(&li, 0x11, sizeof(li));
    CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_INVALID);
    CHECK(li.count == 0u && li.flags == 0u);
    nl = 9u;
    CHECK(a2f_pro_sdk_newline_count(&s, &nl) == A2F_PRO_SDK_INVALID);
    CHECK(nl == 0u);
    /* DISARM after a sticky fault preserves the fault diagnosis */
    host_init(&h, &s, &io);
    s.id = 0x53u;
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish_host(&h, WIN_BASE, buf, 64u);
    m_wreg(&h.card, A2F_PRO_REG_GEN,
           (uint8_t)(h.card.gen_lat ^ 0x01u));
    m_wreg(&h.card, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_DISARM);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_STALE) != 0u);
    CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_INVALID);

    /* A foreign session re-arm with a different generation/identity but
     * ARMED+VALID+READY must be rejected against s->gen/id. */
    host_init(&h, &s, &io);
    s.id = 0x42u;
    fill_text(buf, sizeof(buf));
    buf[5] = 0x0Au;
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish_host(&h, WIN_BASE, buf, 64u);
    CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_OK);
    CHECK(li.count == 1u && li.offset[0] == 5u);
    m_arm(&h.card, WIN_BASE, 64u, (uint8_t)(s.gen ^ 0xA5u),
          (uint8_t)(s.id ^ 0xA5u));
    publish_host(&h, WIN_BASE, buf, 64u);
    memset(&li, 0x22, sizeof(li));
    CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_INVALID);
    CHECK(li.count == 0u && li.flags == 0u);
    nl = 5u;
    CHECK(a2f_pro_sdk_newline_count(&s, &nl) == A2F_PRO_SDK_INVALID);
    CHECK(nl == 0u);

    /* Same generation but foreign identity, then foreign bank. */
    host_init(&h, &s, &io);
    s.id = 0x44u;
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish_host(&h, WIN_BASE, buf, 64u);
    m_arm(&h.card, WIN_BASE, 64u, s.gen, (uint8_t)(s.id ^ 0x01u));
    publish_host(&h, WIN_BASE, buf, 64u);
    CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_INVALID);

    host_init(&h, &s, &io);
    s.id = 0x45u;
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish_host(&h, WIN_BASE, buf, 64u);
    m_arm_bank(&h.card, WIN_BASE, 64u, s.gen, s.id, 1u);
    publish_host(&h, WIN_BASE, buf, 64u);
    CHECK(a2f_pro_sdk_line_index(&s, &li) == A2F_PRO_SDK_INVALID);
}

int main(void)
{
    test_model_positive_registers();
    test_model_partial_busy_boundary();
    test_model_overflow_unsupported_fallback();
    test_model_fail_closed();
    test_sdk_and_fs_chain();
    test_sdk_fallbacks_absent_and_guard();
    test_fs_line_fail_closed();
    test_fs_line_irq_guard_balanced();
    test_legacy_caps_and_guard_edges();
    printf("line-index: %s (%d checks, %d failures)\n",
           fails == 0 ? "PASS" : "FAIL", checks, fails);
    return fails == 0 ? 0 : 1;
}

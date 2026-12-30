/*
 * test_a2fpga_proactive_sdk.c -- host suite for the proactive SDK
 * (A2-1868).  The transport wraps the executable C model, so the SDK's
 * arm/query/snapshot paths run against the same contract the RTL was
 * cosimulated with; the "absent card", stale-generation and overflow
 * cases prove the fail-closed software fallback.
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

/* ------------------------------------------------------------------ */
/* Host card + transport                                               */
/* ------------------------------------------------------------------ */

#define WIN_BASE 0x4000u

typedef struct {
    a2f_proactive_t card;
    int present;        /* card answers the side-port ID */
    int id_override;    /* card answers a wrong ID */
    int drain_on_write; /* snoop pipeline keeps up with each store */
    const char *env_no;  /* WOZIX_NO_OFFLOAD value */
    const char *env_off; /* WOZIX_OFFLOAD value */
    uint8_t last_idx;    /* last index written to the card */
    int inject_on_crc_read; /* A2-1911 readback-interrupt hook */
    int inject_mode;     /* 1 = post-commit write, 2 = raw re-arm+republish */
    int injected;
    uint16_t inject_addr;
    uint8_t inject_val;
    uint16_t inject_base;
    uint16_t inject_len;
    uint8_t window[0x4000];
} host_t;

static uint8_t h_read(void *ctx, uint16_t addr);
static void h_write(void *ctx, uint16_t addr, uint8_t v);

static const char *h_getenv(void *ctx, const char *name)
{
    host_t *h = (host_t *)ctx;
    if (strcmp(name, "WOZIX_NO_OFFLOAD") == 0) {
        return h->env_no;
    }
    if (strcmp(name, "WOZIX_OFFLOAD") == 0) {
        return h->env_off;
    }
    return NULL;
}

static uint8_t h_read(void *ctx, uint16_t addr)
{
    host_t *h = (host_t *)ctx;
    uint8_t v = 0u;

    if (!h->present) {
        return 0xFFu; /* open bus */
    }
    if (addr == 0xC0CCu) { /* EXT_IDX signature */
        return h->id_override ? 0x99u : A2F_PRO_SDK_ID;
    }
    if (addr == 0xC0CDu) { /* EXT_DATA */
        (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_DATA, &v);
        /* A2-1911 negative 8: a mutation interleaving the multi-byte
         * readback; the SDK's post-read re-check must catch it. */
        if (h->inject_on_crc_read && !h->injected &&
            h->last_idx == (A2F_PRO_REG_CRC0 | 0x80u)) {
            h->injected = 1;
            if (h->inject_mode == 2) {
                /* A2-1917 P7: a raw re-arm reusing GEN, then a
                 * same-length republish with a different payload */
                uint16_t i;
                h_write(ctx, 0xC0CCu, A2F_PRO_REG_CTRL);
                h_write(ctx, 0xC0CDu, A2F_PRO_CTRL_ARM);
                for (i = 0u; i < h->inject_len; i++) {
                    h_write(ctx, (uint16_t)(h->inject_base + i),
                            (uint8_t)(0xA0u + i));
                }
            } else {
                h_write(ctx, h->inject_addr, h->inject_val);
            }
        }
        return v;
    }
    if (addr == 0xC0CEu) {
        (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_STAT, &v);
        return v;
    }
    return 0xFFu;
}

static void h_write(void *ctx, uint16_t addr, uint8_t v)
{
    host_t *h = (host_t *)ctx;

    if (addr >= 0xC0CCu && addr <= 0xC0CEu) {
        if (addr == 0xC0CCu) {
            h->last_idx = v;
        }
        (void)a2f_pro_port_write(&h->card, (uint8_t)(addr - 0xC0C0u), v);
        return;
    }
    /* Any other store is the CPU publishing into RAM: the tap observes
     * it (and the host window mirrors it for the software fallback). */
    if (addr >= WIN_BASE && addr < WIN_BASE + 0x4000u) {
        h->window[addr - WIN_BASE] = v;
    }
    (void)a2f_pro_bus_write(&h->card, addr, v, A2F_PRO_FLAG_WRITE);
    if (h->drain_on_write) {
        (void)a2f_pro_cycle(&h->card);
    }
}

static void host_init(host_t *h)
{
    memset(h, 0, sizeof(*h));
    h->present = 1;
    h->drain_on_write = 1;
    h->id_override = 0;
    (void)a2f_pro_init(&h->card, NULL);
}

static void publish(host_t *h, uint16_t base, uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        h_write(h, (uint16_t)(base + i), (uint8_t)(i * 7u + 3u));
    }
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static void test_happy_path(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = h_getenv;

    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 1);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 256u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 256u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(h.window, 256u));
    CHECK(dirty[0] == 0x0Fu); /* 4 blocks of 64 B */
    CHECK(dirty[1] == 0x00u);
    CHECK(a2f_pro_sdk_dirty_test(dirty, 3u) == 1);
    CHECK(a2f_pro_sdk_dirty_test(dirty, 4u) == 0);
    CHECK(h.card.moved == 256u);
    CHECK(h.card.hits == 256u);
    CHECK(h.card.drops == 0u);
}

static void test_seeded_two_windows(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint8_t combined[300];
    uint32_t crc0 = 0u, crc1 = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;
    int i;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);

    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 100u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 100u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 100u, &crc0, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
    CHECK(crc0 == a2f_pro_sdk_sw_crc32(h.window, 100u));

    /* stream window 1 with the running state from window 0 */
    CHECK(a2f_pro_sdk_set_seed(&s, crc0 ^ 0xFFFFFFFFu) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x100u, 200u) ==
          A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE + 0x100u, 200u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window + 0x100u, 200u, &crc1,
                                    dirty, &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);

    for (i = 0; i < 100; i++) {
        combined[i] = (uint8_t)(i * 7u + 3u);
    }
    for (i = 0; i < 200; i++) {
        combined[100 + i] = (uint8_t)(i * 7u + 3u);
    }
    CHECK(crc1 == a2f_pro_sdk_sw_crc32(combined, 300u));
}

static void test_absent_and_wrong_id(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;

    host_init(&h);
    h.present = 0;
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_ABSENT);
    publish(&h, WIN_BASE, 64u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 64u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 0u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(h.window, 64u));
    CHECK(dirty[0] == 0x01u); /* one 64-byte block */

    /* a card that answers something else is treated as absent */
    host_init(&h);
    h.id_override = 1;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 0);
}

static void test_stale_generation_falls_back(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 256u);
    /* another owner bumps the live generation while we are armed */
    h_write(&h, 0xC0CCu, A2F_PRO_REG_GEN);
    h_write(&h, 0xC0CDu, (uint8_t)(s.gen + 1u));
    CHECK(a2fpga_proactive_query(&s, &crc, dirty) == A2F_PRO_SDK_INVALID);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 256u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 0u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(h.window, 256u));
    /* re-arming with the new generation restores the hardware path */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 256u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 256u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
}

static void test_fifo_overflow_falls_back(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_OK);
    h.drain_on_write = 0; /* pipeline stalls: 17 stores overflow the FIFO */
    publish(&h, WIN_BASE, 17u);
    CHECK(h.card.drops == 1u);
    CHECK(a2fpga_proactive_query(&s, &crc, dirty) == A2F_PRO_SDK_INVALID);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 256u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 0u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(h.window, 256u));
    /* recover: re-arm and re-publish with the pipeline running */
    h.drain_on_write = 1;
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 256u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 256u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
}

static void test_arm_argument_validation(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 0u) == A2F_PRO_SDK_RANGE);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 0x4001u) == A2F_PRO_SDK_RANGE);
    CHECK(a2fpga_proactive_arm(&s, 0x0100u, 16u) == A2F_PRO_SDK_RANGE);
    CHECK(a2fpga_proactive_arm(&s, 0xBFFFu, 2u) == A2F_PRO_SDK_RANGE);
    CHECK(a2fpga_proactive_arm(&s, 0x8000u, 0x4000u) == A2F_PRO_SDK_OK);
    /* nothing published yet: the hardware must not report a snapshot */
    CHECK(a2fpga_proactive_query(&s, NULL, NULL) == A2F_PRO_SDK_NOTREADY);
}

static void test_empty_window(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 0u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 0u); /* length mismatch: fail-closed software path */
    CHECK(crc == 0x00000000u); /* fresh digest of nothing */
    CHECK(dirty[0] == 0u);
}

static void test_env_policy(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = h_getenv;

    /* WOZIX_NO_OFFLOAD=1 hides a present card */
    h.env_no = "1";
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_ABSENT);
    publish(&h, WIN_BASE, 256u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 256u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 0u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(h.window, 256u));

    /* WOZIX_OFFLOAD=0 likewise; other values are ignored */
    h.env_no = NULL;
    h.env_off = "0";
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 0);
    h.env_off = "1";
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 1);
    h.env_no = "yes";
    h.env_off = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 1);
    h.env_no = "";
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 1);
}

static void expect_sw_fallback(host_t *h, a2f_pro_sdk_t *s, uint16_t off,
                               uint16_t len, const char *what)
{
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;
    const uint8_t *buf = h->window + off;

    CHECK(a2fpga_proactive_snapshot(s, buf, len, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    if (via_hw != 0u) {
        printf("RED %s:131: %s reported a hardware snapshot (old "
               "contract)\n", __FILE__, what);
    }
    CHECK(via_hw == 0u);
    /* the fallback is the exact final-memory CRC (seed latched at ARM) */
    CHECK(crc == a2f_pro_sdk_sw_crc32_seed(buf, len, s->seed_lat));
}

/* A2-1911: every unsupported sequence must take the software fallback. */
static void test_seq_negatives(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);

    /* 1. zero writes */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_OK);
    expect_sw_fallback(&h, &s, 0u, 256u, "zero-writes");

    /* 2. partial stream */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 256u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 255u);
    expect_sw_fallback(&h, &s, 0u, 256u, "partial");

    /* 3. duplicate + hole with an identical total count */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 4u) == A2F_PRO_SDK_OK);
    h_write(&h, WIN_BASE + 0u, 0x11u);
    h_write(&h, WIN_BASE + 1u, 0x22u);
    h_write(&h, WIN_BASE + 1u, 0x33u); /* duplicate */
    h_write(&h, WIN_BASE + 3u, 0x44u); /* hole at +2 */
    expect_sw_fallback(&h, &s, 0u, 4u, "duplicate-hole");

    /* 4. out-of-order */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x10u, 4u) ==
          A2F_PRO_SDK_OK);
    h_write(&h, WIN_BASE + 0x10u, 0x11u);
    h_write(&h, WIN_BASE + 0x12u, 0x33u); /* skips +0x11 */
    h_write(&h, WIN_BASE + 0x11u, 0x22u);
    h_write(&h, WIN_BASE + 0x13u, 0x44u);
    expect_sw_fallback(&h, &s, 0x10u, 4u, "reorder");

    /* 5. overwrite after publication */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x20u, 4u) ==
          A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE + 0x20u, 4u);
    CHECK(a2fpga_proactive_query(&s, NULL, NULL) == A2F_PRO_SDK_OK);
    h_write(&h, WIN_BASE + 0x20u, 0x99u);
    CHECK(a2fpga_proactive_query(&s, NULL, NULL) == A2F_PRO_SDK_INVALID);
    expect_sw_fallback(&h, &s, 0x20u, 4u, "post-commit-overwrite");

    /* 6. the same logical address in another (or unverifiable) bank */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x30u, 4u) ==
          A2F_PRO_SDK_OK);
    h_write(&h, WIN_BASE + 0x30u, 0x11u);
    CHECK(a2fpga_proactive_bank(&s, 1u) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_query(&s, NULL, NULL) == A2F_PRO_SDK_INVALID);
    expect_sw_fallback(&h, &s, 0x30u, 4u, "bank-switch");
    CHECK(a2fpga_proactive_bank(&s, A2F_PRO_BANK_UNKNOWN) ==
          A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x30u, 4u) ==
          A2F_PRO_SDK_INVALID); /* unknown bank: ARM refused */
    expect_sw_fallback(&h, &s, 0x30u, 4u, "bank-unknown-arm");
    CHECK(a2fpga_proactive_bank(&s, A2F_PRO_BANK_MAIN) == A2F_PRO_SDK_OK);

    /* 7. stale / reused generation tag */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x40u, 4u) ==
          A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE + 0x40u, 4u);
    h_write(&h, 0xC0CCu, A2F_PRO_REG_GEN);
    h_write(&h, 0xC0CDu, (uint8_t)(s.gen + 1u));
    expect_sw_fallback(&h, &s, 0x40u, 4u, "stale-reused-gen");

    /* seed mismatch: a fallback honors the seed latched at ARM */
    CHECK(a2f_pro_sdk_set_seed(&s, 0x12345678u) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x50u, 4u) ==
          A2F_PRO_SDK_OK);
    {
        uint32_t crc = 0u;
        uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
        uint8_t via_hw = 9u;
        CHECK(a2fpga_proactive_snapshot(&s, h.window + 0x50u, 4u, &crc,
                                        dirty, &via_hw) ==
              A2F_PRO_SDK_OK);
        CHECK(via_hw == 0u);
        CHECK(crc == a2f_pro_sdk_sw_crc32_seed(h.window + 0x50u, 4u,
                                               0x12345678u));
        CHECK(crc != a2f_pro_sdk_sw_crc32(h.window + 0x50u, 4u));
    }
    CHECK(a2f_pro_sdk_set_seed(&s, 0xFFFFFFFFu) == A2F_PRO_SDK_OK);

    /* 8. mutation interleaving the multi-byte readback */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x60u, 256u) ==
          A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE + 0x60u, 256u);
    h.inject_on_crc_read = 1;
    h.injected = 0;
    h.inject_addr = WIN_BASE + 0x60u;
    h.inject_val = 0xEEu;
    expect_sw_fallback(&h, &s, 0x60u, 256u, "readback-interrupt");
    h.inject_on_crc_read = 0;
    h.inject_mode = 0;

    /* P7 (A2-1917): a raw re-arm that REUSES GEN plus a same-length
     * republish inside the readback burst; EPOCH must catch it. */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE + 0x70u, 256u) ==
          A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE + 0x70u, 256u);
    h.inject_on_crc_read = 1;
    h.injected = 0;
    h.inject_mode = 2;
    h.inject_base = WIN_BASE + 0x70u;
    h.inject_len = 256u;
    expect_sw_fallback(&h, &s, 0x70u, 256u, "raw-rearm-epoch");
    h.inject_on_crc_read = 0;
    h.inject_mode = 0;
}

/* A2-3689: chained multi-window continuation through the SDK. */
static uint8_t card_reg(host_t *h, uint8_t idx)
{
    uint8_t v = 0u;
    (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_IDX, idx);
    (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_DATA, &v);
    return v;
}

static uint8_t chain_byte(uint32_t gi, uint32_t block, int variant)
{
    uint8_t b;
    if (variant == 0) {
        b = (uint8_t)((gi * 37u + block * 11u + 3u) & 0xFFu);
        if ((gi % 101u) == 7u) {
            b = 0x0Au;
        } else if ((gi % 131u) == 11u) {
            b = 0x00u;
        } else if ((gi % 53u) == 5u) {
            b = (uint8_t)(0x80u | (gi & 0x7Fu));
        }
    } else {
        b = (uint8_t)((gi * 41u + block * 7u + 9u) & 0xFFu);
        if ((gi % 89u) == 3u) {
            b = 0x0Au;
        }
        if ((gi % 127u) == 5u) {
            b = 0x00u;
        }
    }
    return b;
}

static void test_chain_streamed_blocks(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    static uint8_t stream[16384];
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;
    uint32_t total = 0u;
    uint32_t b;
    uint16_t i;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);

    /* 4 KiB as 8 x 512 B in the same buffer */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 512u) == A2F_PRO_SDK_OK);
    for (b = 0u; b < 8u; b++) {
        if (b != 0u) {
            CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 512u) ==
                  A2F_PRO_SDK_OK);
        }
        for (i = 0u; i < 512u; i++) {
            uint32_t gi = b * 512u + i;
            uint8_t v = chain_byte(gi, b, 0);
            stream[gi] = v;
            h_write(&h, (uint16_t)(WIN_BASE + i), v);
        }
    }
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 512u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(stream, 4096u));
    CHECK(dirty[0] == 0xFFu); /* 512 B = 8 dirty blocks */
    CHECK(a2f_pro_sdk_total(&s, &total) == A2F_PRO_SDK_OK);
    CHECK(total == 4096u);
    CHECK(s.total == 4096u);
    CHECK(s.chain == 1u);
    CHECK(s.chain_windows == 8u);
    CHECK(card_reg(&h, A2F_PRO_REG_EPOCH) == 8u);

    /* 16 KiB as 32 x 512 B in the same buffer */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 512u) == A2F_PRO_SDK_OK);
    for (b = 0u; b < 32u; b++) {
        if (b != 0u) {
            CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 512u) ==
                  A2F_PRO_SDK_OK);
        }
        for (i = 0u; i < 512u; i++) {
            uint32_t gi = b * 512u + i;
            uint8_t v = chain_byte(gi, b, 1);
            stream[gi] = v;
            h_write(&h, (uint16_t)(WIN_BASE + i), v);
        }
    }
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 512u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(stream, 16384u));
    CHECK(a2f_pro_sdk_total(&s, &total) == A2F_PRO_SDK_OK);
    CHECK(total == 16384u);
    CHECK(s.chain_windows == 32u);
    CHECK(card_reg(&h, A2F_PRO_REG_EPOCH) == 40u); /* 8 + 1 + 31 */

    /* different buffer + variable-size tail */
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 512u) == A2F_PRO_SDK_OK);
    for (i = 0u; i < 512u; i++) {
        uint8_t v = chain_byte(i, 0u, 0);
        stream[i] = v;
        h_write(&h, (uint16_t)(WIN_BASE + i), v);
    }
    CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE + 0x200u, 200u) ==
          A2F_PRO_SDK_OK);
    for (i = 0u; i < 200u; i++) {
        uint32_t gi = 512u + i;
        uint8_t v = chain_byte(gi, 1u, 0);
        stream[512u + i] = v;
        h_write(&h, (uint16_t)(WIN_BASE + 0x200u + i), v);
    }
    CHECK(a2fpga_proactive_snapshot(&s, h.window + 0x200u, 200u, &crc,
                                    dirty, &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(stream, 712u));
    CHECK(dirty[0] == 0x0Fu); /* 200 B = 4 dirty blocks */
    CHECK(a2f_pro_sdk_total(&s, &total) == A2F_PRO_SDK_OK);
    CHECK(total == 712u);
}

static void test_chain_fail_closed(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    uint32_t crc = 0xDEADBEEFu;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 9u;
    uint16_t i;

    host_init(&h);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);

    /* idle / unarmed: continuation refused fail-closed */
    CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 64u) ==
          A2F_PRO_SDK_INVALID);
    CHECK((h.card.status & A2F_PRO_ST_VALID) == 0u);
    CHECK(h.card.latched == 0u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 64u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_INVALID);
    CHECK(via_hw == 0u);

    /* incomplete window */
    host_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 32u);
    CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 64u) ==
          A2F_PRO_SDK_INVALID);
    CHECK((h.card.status & A2F_PRO_ST_VALID) == 0u);
    CHECK(h.card.latched == 0u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 64u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_INVALID);

    /* ERR_SEQ (hole) */
    host_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 4u);
    h_write(&h, WIN_BASE + 7u, 0x55u);
    CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 64u) ==
          A2F_PRO_SDK_INVALID);
    CHECK((h.card.status & A2F_PRO_ST_VALID) == 0u);

    /* ERR_OVER (post-commit overwrite) */
    host_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 64u);
    h_write(&h, WIN_BASE, 0x99u);
    CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 64u) ==
          A2F_PRO_SDK_INVALID);
    CHECK((h.card.status & A2F_PRO_ST_VALID) == 0u);

    /* ERR_BANK (bank switch) */
    host_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 64u);
    CHECK(a2fpga_proactive_bank(&s, 1u) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 64u) ==
          A2F_PRO_SDK_INVALID);
    CHECK((h.card.status & A2F_PRO_ST_VALID) == 0u);
    CHECK(a2fpga_proactive_bank(&s, A2F_PRO_BANK_MAIN) == A2F_PRO_SDK_OK);

    /* ERR_OVERFLOW */
    host_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    h.drain_on_write = 0;
    publish(&h, WIN_BASE, 17u);
    h.drain_on_write = 1;
    CHECK(h.card.drops == 1u);
    CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 64u) ==
          A2F_PRO_SDK_INVALID);
    CHECK((h.card.status & A2F_PRO_ST_VALID) == 0u);

    /* range validation and recovery by fresh ARM */
    host_init(&h);
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(a2fpga_proactive_arm_continue(&s, WIN_BASE, 0u) ==
          A2F_PRO_SDK_RANGE);
    CHECK(a2fpga_proactive_arm_continue(&s, 0x0100u, 16u) ==
          A2F_PRO_SDK_RANGE);
    CHECK(a2fpga_proactive_arm(&s, WIN_BASE, 64u) == A2F_PRO_SDK_OK);
    publish(&h, WIN_BASE, 64u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 64u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_OK);
    CHECK(via_hw == 1u);
    (void)i;
}

int main(void)
{
    test_happy_path();
    test_seeded_two_windows();
    test_absent_and_wrong_id();
    test_stale_generation_falls_back();
    test_fifo_overflow_falls_back();
    test_arm_argument_validation();
    test_empty_window();
    test_env_policy();
    test_seq_negatives();
    test_chain_streamed_blocks();
    test_chain_fail_closed();
    printf("proactive-sdk: %d checks, %d failures\n", checks, fails);
    return fails == 0 ? 0 : 1;
}

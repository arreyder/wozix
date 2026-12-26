/*
 * test_a2fpga_proactive_wc_crc.c -- A2-3786 host suite for production
 * FPGA wc -l + CRC-32 passive snooping over sequential FS read-buffer
 * windows: ownership/generation/bank coherence, guarded readback,
 * mutation/invalidation, IRQ guard/safety and fail-closed SW fallback.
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
#define WIN_LEN  512u

enum {
    INJ_NONE = 0,
    INJ_IN_WINDOW,
    INJ_BANK,
    INJ_GEN,
    INJ_REARM,
    INJ_OUTSIDE
};

typedef struct {
    unsigned locks;
    unsigned unlocks;
} irq_counts_t;

static void count_lock(void *ctx)
{
    irq_counts_t *c = (irq_counts_t *)ctx;
    c->locks++;
}

static void count_unlock(void *ctx)
{
    irq_counts_t *c = (irq_counts_t *)ctx;
    c->unlocks++;
}

typedef struct {
    a2f_proactive_t card;
    uint8_t window[0x4000];
    uint8_t page;
    unsigned reads;
    unsigned writes;
    int absent;
    int reject_arm;
    int drain_on_write;
    unsigned inject_at;
    int inject_kind;
    int injected;
} host_t;

static void do_inject(host_t *h)
{
    switch (h->inject_kind) {
    case INJ_IN_WINDOW:
        /* post-commit in-window store -> hardware OVER fault */
        h->writes++;
        h->window[0] = 0xEEu;
        (void)a2f_pro_bus_write(&h->card, WIN_BASE, 0xEEu,
                                A2F_PRO_FLAG_WRITE);
        (void)a2f_pro_cycle(&h->card);
        break;
    case INJ_BANK:
        (void)a2f_pro_bank(&h->card, 1u);
        break;
    case INJ_GEN: {
        uint8_t saved_idx = h->card.reg_idx;
        h->card.reg_idx = (uint8_t)(A2F_PRO_REG_GEN | 0x80u);
        (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_DATA,
                                 (uint8_t)(h->card.gen_lat ^ 1u));
        h->card.reg_idx = saved_idx;
        break;
    }
    case INJ_REARM: {
        uint8_t saved_idx = h->card.reg_idx;
        h->card.reg_idx = A2F_PRO_REG_CTRL;
        (void)a2f_pro_port_write(&h->card, A2F_PRO_EXT_DATA,
                                 A2F_PRO_CTRL_ARM);
        h->card.reg_idx = saved_idx;
        break;
    }
    case INJ_OUTSIDE:
        /* ISR scratch store outside the armed window */
        h->writes++;
        h->window[0x2000] = 0xA5u;
        (void)a2f_pro_bus_write(&h->card, 0x6000u, 0xA5u,
                                A2F_PRO_FLAG_WRITE);
        (void)a2f_pro_cycle(&h->card);
        break;
    default:
        break;
    }
    h->injected = 1;
}

static uint8_t h_read(void *ctx, uint16_t addr)
{
    host_t *h = (host_t *)ctx;
    uint8_t v = 0u;

    h->reads++;
    if (h->inject_at != 0u && h->injected == 0 &&
        h->reads >= h->inject_at) {
        do_inject(h);
    }
    if (addr == 0xC0CCu) {
        if (h->absent) {
            return 0x00u;
        }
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

static void h_write(void *ctx, uint16_t addr, uint8_t v)
{
    host_t *h = (host_t *)ctx;

    h->writes++;
    if (addr == 0xC0CFu) {
        h->page = v;
        return;
    }
    if (addr >= 0xC0CCu && addr <= 0xC0CEu) {
        if (addr == 0xC0CDu && h->reject_arm &&
            (h->card.reg_idx & 0x7Fu) == A2F_PRO_REG_CTRL &&
            v == A2F_PRO_CTRL_ARM) {
            return; /* simulated ARM refusal (card stays unarmed) */
        }
        (void)a2f_pro_port_write(&h->card, (uint8_t)(addr - 0xC0C0u), v);
        return;
    }
    if (addr >= WIN_BASE && addr < WIN_BASE + sizeof(h->window)) {
        h->window[addr - WIN_BASE] = v;
    }
    (void)a2f_pro_bus_write(&h->card, addr, v, A2F_PRO_FLAG_WRITE);
    if (h->drain_on_write) {
        (void)a2f_pro_cycle(&h->card);
    }
}

static const char *h_getenv(void *ctx, const char *name)
{
    host_t *h = (host_t *)ctx;
    if (h->absent == 2 && strcmp(name, "WOZIX_NO_OFFLOAD") == 0) {
        return "1";
    }
    return 0;
}

static void host_init(host_t *h, a2f_pro_sdk_t *s, a2f_sdk_io_t *io)
{
    memset(h, 0, sizeof(*h));
    h->drain_on_write = 1;
    (void)a2f_pro_init(&h->card, NULL);
    io->ctx = h;
    io->read = h_read;
    io->write = h_write;
    io->getenv = h_getenv;
    CHECK(a2f_pro_sdk_probe(s, io) == 0);
}

static void host_arm_inject(host_t *h, unsigned after_reads, int kind)
{
    h->inject_at = h->reads + after_reads;
    h->inject_kind = kind;
    h->injected = 0;
}

static uint8_t pattern_byte(uint8_t block, uint16_t off)
{
    return (uint8_t)((uint8_t)(block * 11u + 3u) +
                     (uint8_t)(off * 37u));
}

/* Publish a block through the bus and capture it into oracle at offset. */
static void publish_block(host_t *h, uint16_t base, uint16_t len,
                          uint8_t block, uint8_t *oracle)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        uint8_t b = pattern_byte(block, i);
        if (oracle != NULL) {
            oracle[i] = b;
        }
        h_write(h, (uint16_t)(base + i), b);
    }
}

static uint32_t oracle_crc(const uint8_t *buf, uint32_t len)
{
    return a2f_pro_sdk_sw_crc32_seed(buf, (uint16_t)len, 0xFFFFFFFFu);
}

static uint32_t oracle_crc_stream(const uint8_t *buf, uint32_t len)
{
    uint32_t state = 0xFFFFFFFFu;
    uint32_t off = 0u;
    while (off < len) {
        uint16_t chunk = (uint16_t)((len - off) > 0xFFFFu ? 0xFFFFu :
                                    (len - off));
        state = a2f_pro_sdk_sw_crc32_update(state, buf + off, chunk);
        off += chunk;
    }
    return state ^ 0xFFFFFFFFu;
}

static uint32_t oracle_lines(const uint8_t *buf, uint32_t len)
{
    uint32_t n = 0u;
    uint32_t i;
    for (i = 0u; i < len; i++) {
        if (buf[i] == 0x0Au) {
            n++;
        }
    }
    return n;
}

static int stream_chain(size_t blocks, uint16_t tail, uint8_t *out)
{
    size_t b;
    uint16_t i;
    for (b = 0u; b < blocks; b++) {
        for (i = 0u; i < WIN_LEN; i++) {
            out[b * WIN_LEN + i] = pattern_byte((uint8_t)b, i);
        }
    }
    if (tail != 0u) {
        size_t base = blocks * WIN_LEN;
        for (i = 0u; i < tail; i++) {
            out[base + i] = pattern_byte((uint8_t)blocks, i);
        }
    }
    return 0;
}

static int run_hw_chain(host_t *h, a2f_pro_sdk_t *s, size_t blocks,
                        uint16_t tail, uint8_t *stream,
                        a2f_pro_fs_wc_crc_t *result, int with_dirty,
                        uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS])
{
    a2f_pro_fs_snoop_t ss;
    size_t b;
    int rc;

    a2f_pro_fs_snoop_reset(&ss);
    rc = a2f_pro_fs_snoop_begin_ex(&ss, s, 0x1234u, 7u,
                                   A2F_PRO_BANK_MAIN, WIN_BASE, WIN_LEN, 0u);
    if (rc != A2F_PRO_FS_OK) {
        return rc;
    }
    for (b = 0u; b < blocks; b++) {
        uint16_t wlen = WIN_LEN;
        uint8_t *dst = stream + b * WIN_LEN;
        if (b != 0u) {
            rc = a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE, wlen);
            if (rc != A2F_PRO_FS_OK) {
                return rc;
            }
        }
        publish_block(h, WIN_BASE, wlen, (uint8_t)b, dst);
        rc = a2f_pro_fs_snoop_observe(&ss, h->window, wlen);
        if (rc != A2F_PRO_FS_OK) {
            return rc;
        }
    }
    if (tail != 0u) {
        rc = a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE, tail);
        if (rc != A2F_PRO_FS_OK) {
            return rc;
        }
        publish_block(h, WIN_BASE, tail, (uint8_t)blocks,
                      stream + blocks * WIN_LEN);
        rc = a2f_pro_fs_snoop_observe(&ss, h->window, tail);
        if (rc != A2F_PRO_FS_OK) {
            return rc;
        }
    }
    return a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x1234u, 7u, result,
                                          with_dirty ? dirty : NULL);
}

static void test_hw_chain_and_raw_lf(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t stream[8u * 512u + 200u];
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    unsigned r0, w0;
    uint16_t i;

    host_init(&h, &s, &io);
    CHECK(s.present == 1u);
    (void)stream_chain(8u, 200u, stream);
    CHECK(run_hw_chain(&h, &s, 8u, 200u, stream, &res, 1, dirty) ==
          A2F_PRO_FS_OK);
    CHECK(res.via_hw == 1u);
    CHECK(res.windows == 9u);
    CHECK(res.bytes == 8u * 512u + 200u);
    CHECK(res.crc32 == oracle_crc_stream(stream, sizeof(stream)));
    CHECK(res.lines == oracle_lines(stream, sizeof(stream)));
    CHECK(dirty[0] == 0x0Fu); /* final 200 B window -> blocks 0..3 */
    CHECK(dirty[1] == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);

    /* Production finish retrieval callback accounting: guarded readback
     * (56 accesses) + abort page/CTRL (3) = 59 without dirty, 61 with
     * the 1-byte 512 B dirty burst. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x4321u, 5u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(a2f_pro_fs_snoop_observe(&ss, h.window, 512u) == A2F_PRO_FS_OK);
    r0 = h.reads;
    w0 = h.writes;
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x4321u, 5u, &res, NULL) ==
          A2F_PRO_FS_OK);
    printf("wc-crc: portable hw finish callbacks(no dirty)=%u\n",
           (h.reads - r0) + (h.writes - w0));
    CHECK((h.reads - r0) + (h.writes - w0) == 59u);
    CHECK(res.via_hw == 1u);
    CHECK(res.bytes == 512u);
    CHECK(res.crc32 == oracle_crc(h.window, 512u));
    CHECK(res.lines == oracle_lines(h.window, 512u));

    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x4322u, 6u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    r0 = h.reads;
    w0 = h.writes;
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x4322u, 6u, &res, dirty) ==
          A2F_PRO_FS_OK);
    printf("wc-crc: portable hw finish callbacks(dirty)=%u\n",
           (h.reads - r0) + (h.writes - w0));
    CHECK((h.reads - r0) + (h.writes - w0) == 61u);
    CHECK(dirty[0] == 0xFFu);
    CHECK(dirty[1] == 0u);

    /* Raw $0A semantics: 0x8A/0x0D/0x00 are NOT line feeds. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x99AAu, 3u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    for (i = 0u; i < 512u; i++) {
        h.window[i] = 0x41u;
    }
    h.window[0] = 0x0Au;
    h.window[1] = 0x0Au;
    h.window[2] = 0x8Au;
    h.window[3] = 0x0Du;
    h.window[4] = 0x00u;
    h.window[5] = 0x0Au;
    h.window[63] = 0x0Au;
    h.window[64] = 0x0Au;
    h.window[255] = 0x0Au;
    h.window[510] = 0x0Au;
    h.window[511] = 0x0Au;
    for (i = 0u; i < 512u; i++) {
        h_write(&h, (uint16_t)(WIN_BASE + i), h.window[i]);
    }
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x99AAu, 3u, &res, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(res.lines == 8u);
    CHECK(res.crc32 == oracle_crc(h.window, 512u));
}

static void test_sw_fallback_matches_hw(void)
{
    host_t hw_h, sw_h;
    a2f_pro_sdk_t hw_s, sw_s;
    a2f_sdk_io_t hw_io, sw_io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t hw_res, sw_res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t stream[2u * 512u + 37u];
    unsigned r0, w0;
    size_t b;

    host_init(&hw_h, &hw_s, &hw_io);
    host_init(&sw_h, &sw_s, &sw_io);
    sw_h.absent = 1;
    CHECK(a2f_pro_sdk_probe(&sw_s, &sw_io) == 0);
    CHECK(sw_s.present == 0u);

    /* generate identical stream for both */
    for (b = 0u; b < 2u; b++) {
        uint16_t i;
        for (i = 0u; i < 512u; i++) {
            stream[b * 512u + i] = pattern_byte((uint8_t)b, i);
        }
    }
    {
        uint16_t i;
        for (i = 0u; i < 37u; i++) {
            stream[1024u + i] = pattern_byte(2u, i);
        }
    }
    CHECK(run_hw_chain(&hw_h, &hw_s, 2u, 37u, stream, &hw_res, 0, dirty) ==
          A2F_PRO_FS_OK);
    CHECK(hw_res.via_hw == 1u);

    /* SW fallback on absent card */
    a2f_pro_fs_snoop_reset(&ss);
    r0 = sw_h.reads;
    w0 = sw_h.writes;
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &sw_s, 0x1234u, 7u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(ss.sw_mode == 1u);
    CHECK(ss.last_sdk == A2F_PRO_SDK_ABSENT);
    for (b = 0u; b < 2u; b++) {
        if (b != 0u) {
            CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE,
                                            512u) == A2F_PRO_FS_OK);
        }
        for (uint16_t i = 0u; i < 512u; i++) {
            sw_h.window[i] = stream[b * 512u + i];
        }
        CHECK(a2f_pro_fs_snoop_observe(&ss, sw_h.window, 512u) ==
              A2F_PRO_FS_OK);
    }
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE, 37u) ==
          A2F_PRO_FS_OK);
    for (uint16_t i = 0u; i < 37u; i++) {
        sw_h.window[i] = stream[1024u + i];
    }
    CHECK(a2f_pro_fs_snoop_observe(&ss, sw_h.window, 37u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x1234u, 7u, &sw_res,
                                         dirty) == A2F_PRO_FS_OK);
    CHECK((sw_h.reads - r0) + (sw_h.writes - w0) == 0u);
    CHECK(sw_res.via_hw == 0u);
    CHECK(sw_res.windows == hw_res.windows);
    CHECK(sw_res.bytes == hw_res.bytes);
    CHECK(sw_res.lines == hw_res.lines);
    CHECK(sw_res.crc32 == hw_res.crc32);
    CHECK(sw_res.crc32 == oracle_crc_stream(stream, sizeof(stream)));
    CHECK(sw_res.lines == oracle_lines(stream, sizeof(stream)));
    CHECK(dirty[0] == 0x01u); /* 37 B final window -> block 0 */
    CHECK(dirty[1] == 0u);

    /* strict begin still refuses absent card */
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &sw_s, 0x1234u, 7u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_ERR_SDK);
    CHECK(ss.failed == 1u);

    /* WOZIX_NO_OFFLOAD=1 hides a physically present card */
    host_init(&sw_h, &sw_s, &sw_io);
    sw_h.absent = 2;
    CHECK(a2f_pro_sdk_probe(&sw_s, &sw_io) == 0);
    CHECK(sw_s.present == 0u);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &sw_s, 0x2222u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(ss.sw_mode == 1u);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream, 512u) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x2222u, 1u, &sw_res, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(sw_res.via_hw == 0u);
    CHECK(sw_res.bytes == 512u);
    CHECK(sw_res.crc32 == oracle_crc(stream, 512u));
    CHECK(sw_res.lines == oracle_lines(stream, 512u));

    /* Card present but ARM refused -> fail-closed SW fallback */
    host_init(&sw_h, &sw_s, &sw_io);
    sw_h.reject_arm = 1;
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &sw_s, 0x3333u, 2u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(ss.sw_mode == 1u);
    CHECK(ss.last_sdk != A2F_PRO_SDK_OK);
    CHECK((sw_h.card.status & A2F_PRO_ST_ARMED) == 0u);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream, 512u) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x3333u, 2u, &sw_res, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(sw_res.via_hw == 0u);
    CHECK(sw_res.crc32 == oracle_crc(stream, 512u));
    CHECK(sw_res.lines == oracle_lines(stream, 512u));
}

static void test_ownership_generation_bank(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t stream[512];

    stream_chain(1u, 0u, stream);

    /* wrong owner on production finish */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x1111u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x1112u, 1u, &res, dirty) ==
          A2F_PRO_FS_ERR_OWNER);
    CHECK(res.crc32 == 0u && res.lines == 0u && res.bytes == 0u &&
          res.via_hw == 0u);
    CHECK(dirty[0] == 0u);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);

    /* wrong generation on production finish */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x1111u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x1111u, 2u, &res, dirty) ==
          A2F_PRO_FS_ERR_GEN);
    CHECK(res.crc32 == 0u && res.via_hw == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);

    /* signalled bank switch during session -> ERR_BANK + fail closed */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x2222u, 4u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(a2f_pro_fs_snoop_bank_hook(&ss, 1u) == A2F_PRO_FS_ERR_BANK);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x2222u, 4u, &res, dirty) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(res.crc32 == 0u);

    /* external SDK bank change detected at finish */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x3333u, 4u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(a2fpga_proactive_bank(&s, 2u) == A2F_PRO_SDK_OK);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x3333u, 4u, &res, dirty) ==
          A2F_PRO_FS_ERR_BANK);
    CHECK(res.crc32 == 0u && res.via_hw == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);

    /* explicit owner invalidation disarms and blocks finish */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x4444u, 4u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(a2f_pro_fs_snoop_invalidate(&ss) == A2F_PRO_FS_OK);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x4444u, 4u, &res, dirty) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);
}

static void test_readback_guards_and_invalidation(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t stream[512];
    int kinds[4] = {INJ_IN_WINDOW, INJ_BANK, INJ_GEN, INJ_REARM};
    int k;

    stream_chain(1u, 0u, stream);
    for (k = 0; k < 4; k++) {
        host_init(&h, &s, &io);
        a2f_pro_fs_snoop_reset(&ss);
        CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x5555u, 6u,
                                        A2F_PRO_BANK_MAIN, WIN_BASE, 512u,
                                        0u) == A2F_PRO_FS_OK);
        publish_block(&h, WIN_BASE, 512u, 0u, h.window);
        /* inject during the CRC/NL readback burst (20th read from finish) */
        host_arm_inject(&h, 20u, kinds[k]);
        CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x5555u, 6u, &res,
                                             dirty) ==
              A2F_PRO_FS_ERR_FALLBACK);
        CHECK(h.injected == 1);
        CHECK(res.crc32 == 0u && res.lines == 0u && res.bytes == 0u &&
              res.via_hw == 0u && res.windows == 0u);
        CHECK(dirty[0] == 0u);
        CHECK(ss.failed == 1u && ss.active == 0u);
        CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);
    }

    /* Harmless out-of-window write during readback (ISR scratch store)
     * does not alter the committed snapshot or guard state. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x5555u, 6u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    host_arm_inject(&h, 20u, INJ_OUTSIDE);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x5555u, 6u, &res, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(h.injected == 1);
    CHECK(res.via_hw == 1u);
    CHECK(res.crc32 == oracle_crc(h.window, 512u));
    CHECK(res.bytes == 512u);

    /* Incomplete publication -> NOTREADY/fallback, zero result. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x6666u, 2u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 100u, 0u, h.window);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x6666u, 2u, &res, dirty) ==
          A2F_PRO_FS_ERR_FALLBACK);
    CHECK(ss.last_sdk != A2F_PRO_SDK_OK);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);

    /* Sequence hole fault -> fallback, zero result. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x7777u, 2u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    h_write(&h, WIN_BASE, 0x11u);
    h_write(&h, (uint16_t)(WIN_BASE + 2u), 0x22u);
    h_write(&h, (uint16_t)(WIN_BASE + 1u), 0x33u);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x7777u, 2u, &res, dirty) ==
          A2F_PRO_FS_ERR_FALLBACK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_INVALID);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);

    /* Post-commit overwrite -> INVALID/fallback. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x8888u, 2u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    h_write(&h, WIN_BASE, 0xEEu);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x8888u, 2u, &res, dirty) ==
          A2F_PRO_FS_ERR_FALLBACK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_INVALID);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);

    /* FIFO overflow -> fail closed. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x9999u, 2u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    h.drain_on_write = 0;
    {
        uint8_t b;
        for (b = 0u; b < 17u; b++) {
            h_write(&h, (uint16_t)(WIN_BASE + b), b);
        }
    }
    h.drain_on_write = 1;
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x9999u, 2u, &res, dirty) ==
          A2F_PRO_FS_ERR_FALLBACK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_INVALID);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);

    /* Direct guarded SDK query zeroes outputs on NOTREADY/ABSENT/INVALID. */
    host_init(&h, &s, &io);
    {
        uint32_t crc = 9u, lines = 9u, total = 9u;
        CHECK(a2fpga_proactive_query_wc_crc(&s, &crc, &lines, &total,
                                            dirty) == A2F_PRO_SDK_NOTREADY);
        CHECK(crc == 0u && lines == 0u && total == 0u && dirty[0] == 0u);
        s.present = 0u;
        crc = lines = total = 9u;
        CHECK(a2fpga_proactive_query_wc_crc(&s, &crc, &lines, &total,
                                            dirty) == A2F_PRO_SDK_ABSENT);
        CHECK(crc == 0u && lines == 0u && total == 0u);
    }
    (void)stream;
}

static void test_irq_guard_and_sw_state(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t stream[2u * 512u];
    irq_counts_t gc;

    memset(&gc, 0, sizeof(gc));
    host_init(&h, &s, &io);
    (void)stream_chain(2u, 0u, stream);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, NULL, NULL, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, count_lock, NULL, &gc) ==
          A2F_PRO_FS_ERR_ARG);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, NULL, count_unlock, &gc) ==
          A2F_PRO_FS_ERR_ARG);

    /* SW state machine: observe required before continue/finish. */
    host_init(&h, &s, &io);
    s.present = 0u;
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x1111u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(ss.sw_mode == 1u);
    /* continue before observing first window -> fail closed */
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1111u, 1u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x1111u, 1u, &res, dirty) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);

    /* duplicate observe on second window -> fail closed */
    host_init(&h, &s, &io);
    s.present = 0u;
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x2222u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream, 512u) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream, 512u) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(ss.failed == 1u && ss.active == 0u);

    /* observe wrong length -> ERR_ARG/fail closed */
    host_init(&h, &s, &io);
    s.present = 0u;
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x3333u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream, 64u) == A2F_PRO_FS_ERR_ARG);
    CHECK(ss.failed == 1u && ss.active == 0u);

    /* finish without any observe -> ERR_STATE/zero */
    host_init(&h, &s, &io);
    s.present = 0u;
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x4444u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x4444u, 1u, &res, dirty) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);

    /* Mid-chain HW fault -> ERR_FALLBACK, then rerun same source in SW. */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x5555u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x5555u, 1u, WIN_BASE, 512u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 100u, 1u, h.window); /* incomplete */
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x5555u, 1u, &res, dirty) ==
          A2F_PRO_FS_ERR_FALLBACK);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);
    CHECK(ss.failed == 1u && ss.active == 0u);
    /* rerun same stream on fresh SW session */
    host_init(&h, &s, &io);
    s.present = 0u;
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x5555u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream, 512u) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x5555u, 1u, WIN_BASE, 512u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream + 512u, 512u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x5555u, 1u, &res, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(res.via_hw == 0u);
    CHECK(res.crc32 == oracle_crc_stream(stream, sizeof(stream)));
    CHECK(res.lines == oracle_lines(stream, sizeof(stream)));
    CHECK(res.bytes == 1024u);
    /* observe in HW mode is a no-op and does not read the buffer */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x6666u, 1u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(a2f_pro_fs_snoop_observe(&ss, h.window, 512u) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x6666u, 1u, &res, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(res.via_hw == 1u);
    CHECK(res.crc32 == oracle_crc(h.window, 512u));
}

static void test_irq_guard_counts_and_mutation(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t stream[2u * 512u];
    irq_counts_t gc;
    unsigned l0, u0;

    memset(&gc, 0, sizeof(gc));
    host_init(&h, &s, &io);
    (void)stream_chain(2u, 0u, stream);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, count_lock, count_unlock,
                                         &gc) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x7001u, 9u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    CHECK(gc.locks == 1u && gc.unlocks == 1u);
    l0 = gc.locks;
    u0 = gc.unlocks;
    /* fills are not inside the critical section */
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    CHECK(gc.locks == l0 && gc.unlocks == u0);
    CHECK(a2f_pro_fs_snoop_observe(&ss, h.window, 512u) == A2F_PRO_FS_OK);
    CHECK(gc.locks == l0 && gc.unlocks == u0);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x7001u, 9u, WIN_BASE, 512u) ==
          A2F_PRO_FS_OK);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    publish_block(&h, WIN_BASE, 512u, 1u, h.window);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x7001u, 9u, &res, dirty) ==
          A2F_PRO_FS_OK);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(res.via_hw == 1u);
    CHECK(res.crc32 == oracle_crc_stream(stream, sizeof(stream)));

    /* ISR mutation during readback with guard installed is still caught
     * (guard callbacks model masking; mutation simulated on the host). */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, count_lock, count_unlock,
                                         &gc) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x7002u, 9u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    host_arm_inject(&h, 20u, INJ_BANK);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x7002u, 9u, &res, dirty) ==
          A2F_PRO_FS_ERR_FALLBACK);
    CHECK(gc.locks == l0 + 1u && gc.unlocks == u0 + 1u);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);

    /* SW mode performs no card access and no IRQ guard brackets */
    host_init(&h, &s, &io);
    s.present = 0u;
    a2f_pro_fs_snoop_reset(&ss);
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, count_lock, count_unlock,
                                         &gc) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x7003u, 9u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream, 512u) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x7003u, 9u, &res, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(res.via_hw == 0u);
    CHECK(gc.locks == l0 && gc.unlocks == u0);
}

static void test_cross_client_takeover(void)
{
    host_t h;
    a2f_pro_sdk_t owner_s;
    a2f_pro_sdk_t intruder_s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];

    /* Cross-owner/generation takeover: a second SDK client re-arms the
     * shared physical card with a different IDTAG and commits a fresh
     * matching-length window before the original session finishes. */
    host_init(&h, &owner_s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &owner_s, 0x1234u, 7u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    memset(&intruder_s, 0, sizeof(intruder_s));
    CHECK(a2f_pro_sdk_probe(&intruder_s, &io) == 0);
    CHECK(intruder_s.present == 1u);
    intruder_s.id = (uint8_t)(owner_s.id ^ 0x5Au);
    if (intruder_s.id == 0u) {
        intruder_s.id = 0x5Au;
    }
    CHECK(a2fpga_proactive_bank(&intruder_s, A2F_PRO_BANK_MAIN) ==
          A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_arm(&intruder_s, WIN_BASE, 512u) ==
          A2F_PRO_SDK_OK);
    publish_block(&h, WIN_BASE, 512u, 1u, h.window);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x1234u, 7u, &res, dirty) ==
          A2F_PRO_FS_ERR_FALLBACK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_INVALID);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK(res.crc32 == 0u && res.lines == 0u && res.bytes == 0u &&
          res.windows == 0u && res.via_hw == 0u);
    CHECK(dirty[0] == 0u && dirty[1] == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);

    /* Cross-bank takeover with the same IDTAG: BANK_LAT no longer
     * matches the original session's pinned bank. */
    host_init(&h, &owner_s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &owner_s, 0x5678u, 4u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 0u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, 0u, h.window);
    memset(&intruder_s, 0, sizeof(intruder_s));
    CHECK(a2f_pro_sdk_probe(&intruder_s, &io) == 0);
    CHECK(intruder_s.present == 1u);
    intruder_s.id = owner_s.id;
    CHECK(a2fpga_proactive_bank(&intruder_s, 1u) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_arm(&intruder_s, WIN_BASE, 512u) ==
          A2F_PRO_SDK_OK);
    publish_block(&h, WIN_BASE, 512u, 1u, h.window);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x5678u, 4u, &res, dirty) ==
          A2F_PRO_FS_ERR_FALLBACK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_INVALID);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK(res.crc32 == 0u && res.lines == 0u && res.bytes == 0u &&
          res.windows == 0u && res.via_hw == 0u);
    CHECK(dirty[0] == 0u && dirty[1] == 0u);
    CHECK((h.card.status & A2F_PRO_ST_ARMED) == 0u);
}

static void test_sw_mode_card_isolation(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t stream[512];
    irq_counts_t gc;
    unsigned r0, w0, l0, u0;
    unsigned first_acc, second_acc;
    unsigned first_locks, second_locks;
    unsigned first_unlocks, second_unlocks;

    (void)stream_chain(1u, 0u, stream);
    memset(&gc, 0, sizeof(gc));
    host_init(&h, &s, &io);
    h.reject_arm = 1;

    /* Physically present card refuses ARM; allow_sw enters sw_mode while
     * pro->present remains 1.  Subsequent sw_mode error and invalidation
     * must not touch MMIO or run IRQ callbacks. */
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, count_lock, count_unlock,
                                         &gc) == A2F_PRO_FS_OK);
    r0 = h.reads;
    w0 = h.writes;
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x4444u, 3u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    first_acc = (h.reads - r0) + (h.writes - w0);
    first_locks = gc.locks - l0;
    first_unlocks = gc.unlocks - u0;
    CHECK(ss.sw_mode == 1u);
    CHECK(s.present == 1u);
    r0 = h.reads;
    w0 = h.writes;
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream, 64u) == A2F_PRO_FS_ERR_ARG);
    CHECK(h.reads == r0 && h.writes == w0);
    CHECK(gc.locks == l0 && gc.unlocks == u0);
    CHECK(ss.failed == 1u && ss.active == 0u);

    /* Re-begin from an active sw_mode session must not issue the old
     * session's hardware abort; its access/lock profile matches a fresh
     * begin on the same reject_arm card. */
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_set_irq_guard(&ss, count_lock, count_unlock,
                                         &gc) == A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x4445u, 3u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    CHECK(ss.sw_mode == 1u);
    r0 = h.reads;
    w0 = h.writes;
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x4446u, 3u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    second_acc = (h.reads - r0) + (h.writes - w0);
    second_locks = gc.locks - l0;
    second_unlocks = gc.unlocks - u0;
    CHECK(second_acc == first_acc);
    CHECK(second_locks == first_locks);
    CHECK(second_unlocks == first_unlocks);
    CHECK(ss.sw_mode == 1u);
    CHECK(ss.failed == 0u && ss.active == 1u);

    /* Invalidation in sw_mode on a physically present card is also
     * isolated from MMIO and IRQ callbacks. */
    r0 = h.reads;
    w0 = h.writes;
    l0 = gc.locks;
    u0 = gc.unlocks;
    CHECK(a2f_pro_fs_snoop_invalidate(&ss) == A2F_PRO_FS_OK);
    CHECK(h.reads == r0 && h.writes == w0);
    CHECK(gc.locks == l0 && gc.unlocks == u0);
    CHECK(ss.failed == 1u && ss.active == 0u);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x4446u, 3u, &res, dirty) ==
          A2F_PRO_FS_ERR_STATE);
    CHECK(res.crc32 == 0u && dirty[0] == 0u);
}

static void test_long_sw_chain_over_255_windows(void)
{
    static uint8_t stream[258u * 512u + 17u];
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    size_t b;

    host_init(&h, &s, &io);
    s.present = 0u;
    (void)stream_chain(258u, 17u, stream);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x7004u, 11u,
                                    A2F_PRO_BANK_MAIN, WIN_BASE, 512u, 1u) ==
          A2F_PRO_FS_OK);
    for (b = 0u; b < 258u; b++) {
        if (b != 0u) {
            CHECK(a2f_pro_fs_snoop_continue(&ss, 0x7004u, 11u,
                                            WIN_BASE, 512u) ==
                  A2F_PRO_FS_OK);
        }
        CHECK(a2f_pro_fs_snoop_observe(&ss, stream + b * 512u, 512u) ==
              A2F_PRO_FS_OK);
    }
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x7004u, 11u, WIN_BASE, 17u) ==
          A2F_PRO_FS_OK);
    CHECK(a2f_pro_fs_snoop_observe(&ss, stream + 258u * 512u, 17u) ==
          A2F_PRO_FS_OK);
    CHECK(ss.sw_observed == 259u);
    CHECK(a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x7004u, 11u, &res, NULL) ==
          A2F_PRO_FS_OK);
    CHECK(res.via_hw == 0u);
    CHECK(res.windows == 259u);
    CHECK(res.bytes == 258u * 512u + 17u);
    CHECK(res.crc32 == oracle_crc_stream(stream, sizeof(stream)));
    CHECK(res.lines == oracle_lines(stream, sizeof(stream)));
}

int main(void)
{
    test_hw_chain_and_raw_lf();
    test_sw_fallback_matches_hw();
    test_ownership_generation_bank();
    test_readback_guards_and_invalidation();
    test_irq_guard_and_sw_state();
    test_irq_guard_counts_and_mutation();
    test_cross_client_takeover();
    test_sw_mode_card_isolation();
    test_long_sw_chain_over_255_windows();
    printf("wc-crc: %s (%d checks, %d failures)\n",
           fails == 0 ? "PASS" : "FAIL", checks, fails);
    return fails == 0 ? 0 : 1;
}

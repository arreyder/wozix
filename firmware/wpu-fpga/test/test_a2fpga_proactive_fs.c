/*
 * test_a2fpga_proactive_fs.c -- host suite for the A2-3771 sequential
 * filesystem read-buffer snoop session prototype.
 *
 * The transport wraps the executable proactive C model and counts every
 * side-port callback.  Positive cases model the Wozix 512-byte refill
 * pattern (same buffer across 8 blocks, plus a different-buffer tail)
 * and verify cumulative CRC32/TOTAL/dirty against an independent host
 * oracle.  Negative cases prove explicit ownership/generation/bank
 * checks and hardware faults abort fail-closed instead of leaking a
 * partial or stale chain.  It also records the portable continuation
 * callback count (25 before A2-3771 -> 19 after the auto-increment burst
 * and LATCH/EPOCH pairing).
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

typedef struct {
    a2f_proactive_t card;
    uint8_t window[0x4000];
    uint8_t page;       /* last $C0CF single-slot bank-page write */
    unsigned reads;
    unsigned writes;
} host_t;

static uint8_t h_read(void *ctx, uint16_t addr)
{
    host_t *h = (host_t *)ctx;
    uint8_t v = 0u;

    h->reads++;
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

static void h_write(void *ctx, uint16_t addr, uint8_t v)
{
    host_t *h = (host_t *)ctx;

    h->writes++;
    if (addr == 0xC0CFu) {
        h->page = v; /* single-slot page select (model ignores it) */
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
    (void)a2f_pro_cycle(&h->card); /* pipeline keeps up with stores */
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

static uint8_t next_stream_byte(uint8_t *v)
{
    uint8_t b = *v;
    *v = (uint8_t)((uint8_t)(*v << 1) ^ (uint8_t)(*v >> 7) ^ 0x3Du);
    return b;
}

static void publish_block(host_t *h, uint16_t base, uint16_t len, uint8_t *v,
                          uint8_t *oracle)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        uint8_t b = next_stream_byte(v);
        if (oracle != NULL) {
            oracle[i] = b;
        }
        h_write(h, (uint16_t)(base + i), b);
    }
}

static uint8_t card_status(host_t *h)
{
    uint8_t st = 0u;
    (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_STAT, &st);
    return st;
}

static void test_positive_same_buffer_chain(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    uint8_t stream[4096];
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint32_t crc = 0u, total = 0u;
    uint8_t via_hw = 0u;
    uint8_t v = 1u;
    unsigned b;

    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x1234u, 7u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    for (b = 0u; b < 8u; b++) {
        if (b != 0u) {
            CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE,
                                            512u) == A2F_PRO_FS_OK);
        }
        publish_block(&h, WIN_BASE, 512u, &v, stream + b * 512u);
        /* per-window MOVED restarts at each ARM_CONTINUE; TOTAL carries */
        CHECK(h.card.moved == 512u);
        CHECK(h.card.total == (uint32_t)((b + 1u) * 512u));
    }
    CHECK(ss.windows == 8u);
    CHECK(ss.expected == 4096u);
    CHECK(s.chain == 1u);
    CHECK(s.chain_windows == 8u);
    CHECK(a2f_pro_fs_snoop_finish(&ss, 0x1234u, 7u, h.window, &crc, dirty,
                                  &via_hw, &total) == A2F_PRO_FS_OK);
    CHECK(via_hw == 1u);
    CHECK(total == 4096u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(stream, 4096u));
    CHECK(crc == 0xcd0040c2u); /* same evolving pattern as chain guest */
    CHECK(dirty[0] == 0xFFu); /* final 512-byte window = 8 dirty blocks */
    CHECK(dirty[1] == 0x00u);
    CHECK(ss.active == 0u);
    CHECK(ss.failed == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
    /* finished session refuses further use */
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_STATE);
}

static void test_positive_different_buffer_tail(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    uint8_t stream[712];
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint32_t crc = 0u, total = 0u;
    uint8_t via_hw = 0u;
    uint8_t v = 0x5Au;

    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0xBEEFu, 1u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, stream);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0xBEEFu, 1u, WIN_ALT, 200u) ==
          A2F_PRO_FS_OK);
    publish_block(&h, WIN_ALT, 200u, &v, stream + 512u);
    CHECK(a2f_pro_fs_snoop_finish(
              &ss, 0xBEEFu, 1u, h.window + (WIN_ALT - WIN_BASE), &crc, dirty,
              &via_hw, &total) == A2F_PRO_FS_OK);
    CHECK(via_hw == 1u);
    CHECK(total == 712u);
    CHECK(crc == a2f_pro_sdk_sw_crc32(stream, 712u));
    CHECK(dirty[0] == 0x0Fu); /* 200 B -> blocks 0..3 */
    CHECK(dirty[1] == 0x00u);
    CHECK(ss.windows == 2u);
    CHECK(ss.expected == 712u);
    CHECK(ss.base == WIN_ALT);
    CHECK(ss.len == 200u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
}

static void test_owner_and_generation_fail_closed(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    uint32_t crc = 0u, total = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint8_t v = 1u;

    /* wrong owner on continue */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x1234u, 7u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1235u, 7u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_OWNER);
    CHECK(ss.failed == 1u);
    CHECK(ss.active == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
    CHECK(a2fpga_proactive_snapshot(&s, h.window, 512u, &crc, dirty,
                                    &via_hw) == A2F_PRO_SDK_INVALID);
    CHECK(via_hw == 0u);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x1234u, 7u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_STATE);

    /* wrong generation on continue */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x2222u, 1u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x2222u, 2u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_GEN);
    CHECK(ss.failed == 1u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);

    /* wrong owner on finish */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x3333u, 9u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_finish(&ss, 0x3334u, 9u, h.window, &crc, dirty,
                                  &via_hw, &total) == A2F_PRO_FS_ERR_OWNER);
    CHECK(crc == 0u);
    CHECK(via_hw == 0u);
    CHECK(total == 0u);
    CHECK(dirty[0] == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
}

static void test_bank_coherence_fail_closed(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    uint32_t crc = 0u, total = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint8_t v = 1u;

    /* signalled bank hook changes bank mid-session -> ERR_BANK + abort */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x4444u, 4u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_bank_hook(&ss, 1u) == A2F_PRO_FS_ERR_BANK);
    CHECK(ss.failed == 1u);
    CHECK(ss.active == 0u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x4444u, 4u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_STATE);

    /* idle bank hook updates the SDK bank for the next begin */
    CHECK(a2f_pro_fs_snoop_bank_hook(&ss, 1u) == A2F_PRO_FS_OK);
    CHECK(s.bank == 1u);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x4444u, 5u, 1u, WIN_BASE,
                                 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_finish(&ss, 0x4444u, 5u, h.window, &crc, dirty,
                                  &via_hw, &total) == A2F_PRO_FS_OK);
    CHECK(via_hw == 1u);
    CHECK(total == 512u);

    /* SDK bank change outside the session hook is detected on continue */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x5555u, 2u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2fpga_proactive_bank(&s, 2u) == A2F_PRO_SDK_OK);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x5555u, 2u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_BANK);
    CHECK(ss.failed == 1u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
}

static void test_reused_owner_generation(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    uint32_t crc = 0u, total = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint8_t v = 1u;
    uint8_t old_id;

    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7777u, 1u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    old_id = ss.idtag;
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_finish(&ss, 0x7777u, 1u, h.window, &crc, dirty,
                                  &via_hw, &total) == A2F_PRO_FS_OK);

    /* same owner, new generation: old generation cannot continue it */
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x7777u, 2u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    CHECK(ss.idtag != old_id);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x7777u, 1u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_GEN);
    CHECK(ss.failed == 1u);
}

static void test_bad_arguments_and_absent(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;

    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0u, 1u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_ERR_ARG);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 1u, 0u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_ERR_ARG);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 1u, 1u, A2F_PRO_BANK_UNKNOWN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_ERR_ARG);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 1u, 1u, A2F_PRO_BANK_MAIN,
                                 0x0100u, 512u) == A2F_PRO_FS_ERR_ARG);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 1u, 1u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 0u) == A2F_PRO_FS_ERR_ARG);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 1u, 1u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 0x4001u) == A2F_PRO_FS_ERR_ARG);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 1u, 1u, A2F_PRO_BANK_MAIN,
                                 0xBFFFu, 2u) == A2F_PRO_FS_ERR_ARG);
    CHECK(a2f_pro_fs_snoop_bank_hook(&ss, A2F_PRO_BANK_UNKNOWN) ==
          A2F_PRO_FS_ERR_ARG);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);

    /* card absent */
    host_init(&h, &s, &io);
    s.present = 0u;
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 1u, 1u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_ERR_SDK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_ABSENT);
    CHECK(ss.failed == 1u);
}

static void test_partial_and_sequence_faults(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    uint8_t v = 1u;

    /* partial publication: hardware refuses ARM_CONTINUE */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x8888u, 3u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 100u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x8888u, 3u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_SDK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_INVALID);
    CHECK(ss.failed == 1u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);

    /* extra/out-of-order store triggers sticky SEQ fault */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0x9999u, 3u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    h_write(&h, WIN_BASE, 0x11u);
    h_write(&h, (uint16_t)(WIN_BASE + 2u), 0x22u); /* hole at +1 */
    h_write(&h, (uint16_t)(WIN_BASE + 1u), 0x33u);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0x9999u, 3u, WIN_BASE, 512u) ==
          A2F_PRO_FS_ERR_SDK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_INVALID);
    CHECK(ss.failed == 1u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);

    /* invalid next window disarms fail-closed */
    host_init(&h, &s, &io);
    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0xAAAAu, 3u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0xAAAAu, 3u, 0x0100u, 16u) ==
          A2F_PRO_FS_ERR_SDK);
    CHECK(ss.last_sdk == A2F_PRO_SDK_RANGE);
    CHECK(ss.failed == 1u);
    CHECK((card_status(&h) & A2F_PRO_ST_ARMED) == 0u);
}

static void test_bank_page_select_and_callback_count(void)
{
    host_t h;
    a2f_pro_sdk_t s;
    a2f_sdk_io_t io;
    a2f_pro_fs_snoop_t ss;
    uint8_t v = 1u;
    unsigned r0, w0;

    host_init(&h, &s, &io);
    /* A2-3771 bugfix: bank hook selects the proactive page before BANK */
    h.page = 0u;
    CHECK(a2fpga_proactive_bank(&s, A2F_PRO_BANK_MAIN) == A2F_PRO_SDK_OK);
    CHECK(h.page == A2F_PRO_EXT_BANK_PRO);

    a2f_pro_fs_snoop_reset(&ss);
    CHECK(a2f_pro_fs_snoop_begin(&ss, &s, 0xBBBBu, 42u, A2F_PRO_BANK_MAIN,
                                 WIN_BASE, 512u) == A2F_PRO_FS_OK);
    publish_block(&h, WIN_BASE, 512u, &v, NULL);
    r0 = h.reads;
    w0 = h.writes;
    CHECK(a2f_pro_fs_snoop_continue(&ss, 0xBBBBu, 42u, WIN_BASE, 512u) ==
          A2F_PRO_FS_OK);
    printf("fs-snoop: portable arm_continue callbacks=%u (writes=%u reads=%u)\n",
           (h.reads - r0) + (h.writes - w0), h.writes - w0, h.reads - r0);
    CHECK((h.reads - r0) + (h.writes - w0) == 19u);
    CHECK(h.writes - w0 == 15u);
    CHECK(h.reads - r0 == 4u);
}

int main(void)
{
    test_positive_same_buffer_chain();
    test_positive_different_buffer_tail();
    test_owner_and_generation_fail_closed();
    test_bank_coherence_fail_closed();
    test_reused_owner_generation();
    test_bad_arguments_and_absent();
    test_partial_and_sequence_faults();
    test_bank_page_select_and_callback_count();
    printf("fs-snoop: %s (%d checks, %d failures)\n",
           fails == 0 ? "PASS" : "FAIL", checks, fails);
    return fails == 0 ? 0 : 1;
}

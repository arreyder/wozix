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
    uint8_t window[0x4000];
} host_t;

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
    CHECK(a2fpga_proactive_query(&s, NULL, NULL) == A2F_PRO_SDK_OK);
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
    CHECK(via_hw == 1u);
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
    printf("proactive-sdk: %d checks, %d failures\n", checks, fails);
    return fails == 0 ? 0 : 1;
}

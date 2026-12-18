/*
 * HOST unit tests for the portable wpu_e2e_client (A2-1667).
 *
 * A fake WPU window answers the E2E-CRC32 demand op (10) from a local
 * buffer, with modes for absent hardware, a never-ready window and the
 * bypass environment. The client must return identical standard CRC32
 * values on the hardware and software paths, honour the override, fall
 * back on timeout and reject malformed requests.
 */
#include <stdio.h>
#include <string.h>

#include "wpu_e2e_client.h"

static int checks;
static int fails;

#define CHECK(cond, msg)                                                  \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            fails++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));        \
        }                                                                 \
    } while (0)

typedef struct {
    uint8_t regs[16];
    uint8_t mem[65536];
    int absent;        /* ID reads 0 */
    int never_ready;   /* demand op never sets READY */
    int cached;        /* set CTRL.CACHED on completion */
    const char *env_no;
    const char *env_off;
    unsigned demands;
} dev_t;

static dev_t D;
static wpu_e2e_client_t C;
static wpu_e2e_client_io_t IO;

static uint8_t io_rd(void *ctx, uint8_t off)
{
    dev_t *d = (dev_t *)ctx;
    if (off == WPU_E2E_REG_ID) {
        return d->absent ? 0x00u : WPU_E2E_ID_VALUE;
    }
    return d->regs[off];
}

static void io_wr(void *ctx, uint8_t off, uint8_t val)
{
    dev_t *d = (dev_t *)ctx;
    if (off == WPU_E2E_REG_CTRL && (val & WPU_E2E_CTRL_START) &&
        ((val & 0x0Fu) == WPU_E2E_OP_CRC32 ||
         (val & 0x0Fu) == WPU_E2E_OP_CRC32_SEEDED)) {
        uint16_t addr = (uint16_t)(d->regs[WPU_E2E_REG_A0] |
                                   ((uint16_t)d->regs[WPU_E2E_REG_A0 + 1] << 8));
        uint16_t len = (uint16_t)(d->regs[WPU_E2E_REG_B0] |
                                  ((uint16_t)d->regs[WPU_E2E_REG_B0 + 1] << 8));
        uint32_t seed = (uint32_t)d->regs[WPU_E2E_REG_R0] |
                        ((uint32_t)d->regs[WPU_E2E_REG_R0 + 1] << 8) |
                        ((uint32_t)d->regs[WPU_E2E_REG_R0 + 2] << 16) |
                        ((uint32_t)d->regs[WPU_E2E_REG_R0 + 3] << 24);
        uint32_t crc = wpu_e2e_client_sw_crc32_seeded(&d->mem[addr], len,
                                                      (val & 0x0Fu) ==
                                                      WPU_E2E_OP_CRC32_SEEDED
                                                          ? seed
                                                          : 0u);
        d->demands++;
        d->regs[WPU_E2E_REG_R0] = (uint8_t)(crc & 0xFFu);
        d->regs[WPU_E2E_REG_R0 + 1] = (uint8_t)((crc >> 8) & 0xFFu);
        d->regs[WPU_E2E_REG_R0 + 2] = (uint8_t)((crc >> 16) & 0xFFu);
        d->regs[WPU_E2E_REG_R0 + 3] = (uint8_t)((crc >> 24) & 0xFFu);
        if (!d->never_ready) {
            d->regs[WPU_E2E_REG_STATUS] = WPU_E2E_STATUS_READY;
        }
        d->regs[WPU_E2E_REG_CTRL] =
            (uint8_t)((d->cached ? WPU_E2E_CTRL_CACHED : 0u) | 0x0Au);
        return;
    }
    d->regs[off] = val;
}

static const char *io_getenv(void *ctx, const char *name)
{
    dev_t *d = (dev_t *)ctx;
    if (strcmp(name, "WOZIX_NO_OFFLOAD") == 0) {
        return d->env_no;
    }
    if (strcmp(name, "WOZIX_OFFLOAD") == 0) {
        return d->env_off;
    }
    return NULL;
}

static uint8_t io_peek(void *ctx, uint16_t addr)
{
    return ((dev_t *)ctx)->mem[addr];
}

static uint16_t io_addr_of(void *ctx, const void *p)
{
    return (uint16_t)((const uint8_t *)p - ((dev_t *)ctx)->mem);
}

static void reset_dev(void)
{
    unsigned i;
    memset(&D, 0, sizeof(D));
    memset(&C, 0, sizeof(C));
    for (i = 0u; i < 65536u; i++) {
        D.mem[i] = (uint8_t)(0x11u + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
    }
    IO.ctx = &D;
    IO.rd = io_rd;
    IO.wr = io_wr;
    IO.getenv = io_getenv;
    IO.peek = io_peek;
    IO.addr_of = io_addr_of;
}

static void test_probe_and_policy(void)
{
    reset_dev();
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "init");
    CHECK(C.present == 1u, "present probe");
    CHECK(wpu_e2e_client_ready(&C) == 1, "ready");
    CHECK(wpu_e2e_client_init(NULL, &IO) == -1, "NULL client rejected");
    CHECK(wpu_e2e_client_init(&C, NULL) == -1, "NULL io rejected");

    reset_dev();
    D.absent = 1;
    wpu_e2e_client_init(&C, &IO);
    CHECK(C.present == 0u && wpu_e2e_client_ready(&C) == 0, "absent probe");

    reset_dev();
    D.env_no = "1";
    wpu_e2e_client_init(&C, &IO);
    CHECK(C.present == 1u && C.bypass == 1u && wpu_e2e_client_ready(&C) == 0,
          "NO_OFFLOAD bypass");

    reset_dev();
    D.env_off = "0";
    wpu_e2e_client_init(&C, &IO);
    CHECK(C.bypass == 1u, "OFFLOAD=0 bypass");

    reset_dev();
    D.env_no = "01";
    D.env_off = "yes";
    wpu_e2e_client_init(&C, &IO);
    CHECK(C.bypass == 0u, "non-exact env does not bypass");

    CHECK(wpu_e2e_client_offload_enabled(NULL, NULL) == 1, "policy default");
    CHECK(wpu_e2e_client_offload_enabled("1", NULL) == 0, "policy no1");
    CHECK(wpu_e2e_client_offload_enabled(NULL, "0") == 0, "policy off0");
}

static void test_hw_vs_sw_equivalence(void)
{
    static const uint16_t sizes[] = { 1u, 63u, 64u, 255u, 256u, 1024u,
                                      4096u };
    size_t k;
    for (k = 0u; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        uint16_t len = sizes[k];
        uint32_t hw = 0u;
        uint32_t sw;
        reset_dev();
        D.cached = (k % 2u) ? 1 : 0;
        wpu_e2e_client_init(&C, &IO);
        CHECK(wpu_e2e_client_crc32(&C, 0x4000u, len, &hw) == 0,
              "hw crc runs");
        sw = wpu_e2e_client_sw_crc32(&D.mem[0x4000u], len);
        CHECK(hw == sw, "hw crc == sw crc");
        CHECK(C.hw_used == 1u, "hw used");
        CHECK(C.last_cached == (uint8_t)D.cached, "cached telemetry");
        CHECK(C.last_polls >= 1u && C.last_polls < WPU_E2E_CLIENT_POLL_LIMIT,
              "poll count sane");
        /* buffer variant with addr_of */
        {
            uint32_t hw2 = 0u;
            CHECK(wpu_e2e_client_crc32_buf(&C, &D.mem[0x4000u], len,
                                           &hw2) == 0,
                  "hw buf crc runs");
            CHECK(hw2 == sw, "hw buf crc == sw crc");
        }
    }
}

static void test_fallbacks(void)
{
    uint32_t out = 0u;
    uint32_t sw;

    /* absent -> software */
    reset_dev();
    D.absent = 1;
    sw = wpu_e2e_client_sw_crc32(&D.mem[0x4000u], 512u);
    wpu_e2e_client_init(&C, &IO);
    CHECK(wpu_e2e_client_crc32(&C, 0x4000u, 512u, &out) == 0, "absent sw");
    CHECK(out == sw && C.hw_used == 0u, "absent -> sw result");
    CHECK(D.demands == 0u, "absent -> no card demand");

    /* bypass -> software */
    reset_dev();
    D.env_no = "1";
    wpu_e2e_client_init(&C, &IO);
    out = 0u;
    CHECK(wpu_e2e_client_crc32(&C, 0x4000u, 512u, &out) == 0, "bypass sw");
    CHECK(out == sw && C.hw_used == 0u, "bypass -> sw result");
    CHECK(D.demands == 0u, "bypass -> no card demand");

    /* never ready -> timeout then software */
    reset_dev();
    D.never_ready = 1;
    wpu_e2e_client_init(&C, &IO);
    out = 0u;
    CHECK(wpu_e2e_client_crc32(&C, 0x4000u, 512u, &out) == 0,
          "timeout fallback");
    CHECK(out == sw && C.hw_used == 0u, "timeout -> sw result");
    CHECK(C.last_polls == WPU_E2E_CLIENT_POLL_LIMIT, "poll budget spent");

    /* bad arguments */
    reset_dev();
    wpu_e2e_client_init(&C, &IO);
    CHECK(wpu_e2e_client_crc32(&C, 0x4000u, 0u, &out) == -1, "len 0");
    CHECK(wpu_e2e_client_crc32(&C, 0x4000u, 16u, NULL) == -1, "NULL out");
    CHECK(wpu_e2e_client_crc32_buf(&C, NULL, 16u, &out) == -1, "NULL buf");
    CHECK(wpu_e2e_client_crc32(NULL, 0x4000u, 16u, &out) == -1, "NULL client");
}

static void test_hostile_state(void)
{
    /* A timeout fallback must not leave the window armed; the next demand
     * still works. */
    uint32_t out = 0u;
    reset_dev();
    D.never_ready = 1;
    wpu_e2e_client_init(&C, &IO);
    wpu_e2e_client_crc32(&C, 0x4000u, 64u, &out);
    D.never_ready = 0;
    out = 0u;
    CHECK(wpu_e2e_client_crc32(&C, 0x4000u, 64u, &out) == 0 &&
              C.hw_used == 1u,
          "recovery after timeout");
    CHECK(out == wpu_e2e_client_sw_crc32(&D.mem[0x4000u], 64u),
          "recovery result");
}

static void test_seeded(void)
{
    uint32_t whole;
    uint32_t c0 = 0u;
    uint32_t c1 = 0u;
    uint32_t c2 = 0u;
    uint32_t sw0;
    uint32_t sw1;
    unsigned split = 100u;

    reset_dev();
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "seeded init");
    whole = wpu_e2e_client_sw_crc32(&D.mem[0x3000], 300u);

    /* the freestanding reference with seed 0 is the fresh value; the
     * seeded recurrence chains the same way zlib's crc32 does */
    CHECK(wpu_e2e_client_sw_crc32_seeded(&D.mem[0x3000], 300u, 0u) == whole,
          "seeded reference with seed 0 equals fresh");
    sw0 = wpu_e2e_client_sw_crc32_seeded(&D.mem[0x3000], split, 0u);
    sw1 = wpu_e2e_client_sw_crc32_seeded(&D.mem[0x3000 + split],
                                         300u - split, sw0);
    CHECK(sw1 == whole, "software seeded chain equals one-shot");

    /* hardware seeded demand, chained over two chunks */
    CHECK(wpu_e2e_client_crc32_seeded(&C, 0x3000u, (uint16_t)split, 0u,
                                      &c0) == 0, "hw seeded chunk 0");
    CHECK(C.hw_used == 1u && D.demands == 1u, "hw seeded used the window");
    CHECK(wpu_e2e_client_crc32_seeded(&C, (uint16_t)(0x3000u + split),
                                      (uint16_t)(300u - split), c0,
                                      &c1) == 0, "hw seeded chunk 1");
    CHECK(c1 == whole && c0 == sw0, "hw seeded chain equals one-shot");
    CHECK(D.demands == 2u, "two seeded demands");

    /* buffer variant through the pointer mapper */
    CHECK(wpu_e2e_client_crc32_buf_seeded(&C, &D.mem[0x3000], 300u, 0u,
                                          &c2) == 0, "buf seeded fresh");
    CHECK(c2 == whole, "buf seeded equals one-shot");

    /* bypass falls back to the same chained value */
    D.env_off = "0";
    memset(&C, 0, sizeof(C));
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "reinit bypass");
    D.demands = 0u;
    CHECK(wpu_e2e_client_crc32_seeded(&C, 0x3000u, (uint16_t)split, 0u,
                                      &c0) == 0, "bypass seeded chunk 0");
    CHECK(wpu_e2e_client_crc32_seeded(&C, (uint16_t)(0x3000u + split),
                                      (uint16_t)(300u - split), c0,
                                      &c1) == 0, "bypass seeded chunk 1");
    CHECK(c1 == whole && D.demands == 0u, "bypass seeded is software, no demand");
    D.env_off = NULL;

    /* absent card also falls back to the chained software value */
    D.absent = 1;
    memset(&C, 0, sizeof(C));
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "reinit absent");
    CHECK(wpu_e2e_client_crc32_seeded(&C, 0x3000u, 300u, 0u, &c1) == 0,
          "absent seeded");
    CHECK(c1 == whole, "absent seeded value");
    D.absent = 0;

    /* a never-ready window times out into the seeded software path */
    D.never_ready = 1;
    D.regs[WPU_E2E_REG_STATUS] = 0u; /* the previous demand left READY set */
    memset(&C, 0, sizeof(C));
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "reinit never-ready");
    CHECK(wpu_e2e_client_crc32_seeded(&C, 0x3000u, 300u, 0u, &c1) == 0,
          "timeout seeded");
    CHECK(c1 == whole && C.hw_used == 0u, "timeout seeded falls back");
    D.never_ready = 0;

    CHECK(wpu_e2e_client_crc32_seeded(NULL, 0u, 1u, 0u, &c1) != 0,
          "NULL client rejected");
    CHECK(wpu_e2e_client_crc32_seeded(&C, 0x3000u, 0u, 0u, &c1) != 0,
          "zero length rejected");
    CHECK(wpu_e2e_client_crc32_buf_seeded(&C, NULL, 1u, 0u, &c1) != 0,
          "NULL buffer rejected");
}

int main(void)
{
    test_probe_and_policy();
    test_hw_vs_sw_equivalence();
    test_fallbacks();
    test_hostile_state();
    test_seeded();
    printf("wpu_e2e_client: %d checks, %d failures\n", checks, fails);
    if (fails == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}

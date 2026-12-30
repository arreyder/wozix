/*
 * test_a2fpga_coproc_window.c -- both guest SDKs through the unified
 * single-slot window (A2-1913, GitHub #18 Gate 2).
 *
 * The mux model below is the executable twin of rtl/a2fpga_coproc_top.v:
 * one 16-byte window ($C0C0-$C0CF), a versioned bank register at offset
 * 0xF (0x00 = passive tap page, 0x01 = proactive side-port page,
 * anything else keeps the bank), and zero response outside the window
 * (slot 5 `$C0D0-$C0DF` is never decoded).
 *
 * The suite drives the real SDKs (`a2fpga_tap_guest` and
 * `a2fpga_proactive_sdk`) over that mux and proves they can interleave:
 * the proactive SDK leaves the bank on its page and the tap helper still
 * finds its own registers (and vice versa), with every access in the
 * correct page and unmapped/out-of-window reads answering 0 with no
 * response.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_tap_guest.h"
#include "a2fpga_tap_mmio.h"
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

#define WIN_BASE A2F_CARD_WINDOW_BASE /* 0xC0C0 (slot 4) */

typedef struct {
    a2f_mmio_t       tap;
    a2f_tap_record_t ring[256];
    a2f_proactive_t  pro;
    uint8_t          bank;
    int              last_oe;      /* the top's data_oe */
} coproc_t;

static int in_window(uint16_t addr)
{
    return (addr & 0xFFF0u) == WIN_BASE; /* $C0C0-$C0CF only */
}

static uint8_t mux_read(void *ctx, uint16_t addr)
{
    coproc_t *c = (coproc_t *)ctx;
    uint8_t off;

    if (!in_window(addr)) {
        c->last_oe = 0;
        return 0x00u; /* slot 5 / outside the window: no response */
    }
    off = (uint8_t)(addr & 0x0Fu);
    if (c->bank == 0u) {
        c->last_oe = 1;
        return a2f_mmio_read(&c->tap, off);
    }
    if (off >= A2F_PRO_EXT_IDX && off <= A2F_PRO_EXT_STAT) {
        uint8_t v = 0u;
        (void)a2f_pro_port_read(&c->pro, off, &v);
        c->last_oe = 1;
        return v;
    }
    c->last_oe = 0; /* unmapped bank-1 offset: fail closed */
    return 0x00u;
}

static void mux_write(void *ctx, uint16_t addr, uint8_t v)
{
    coproc_t *c = (coproc_t *)ctx;
    uint8_t off;

    if (!in_window(addr)) {
        return; /* never reachable from slot 5 */
    }
    off = (uint8_t)(addr & 0x0Fu);
    if (off == A2F_PRO_EXT_BANK) {
        if (v == A2F_PRO_EXT_BANK_PRO) {
            c->bank = 1u;
        } else if (v == A2F_PRO_EXT_BANK_TAP) {
            c->bank = 0u;
        }
        return;
    }
    if (c->bank == 0u) {
        a2f_mmio_write(&c->tap, off, v);
    } else if (off >= A2F_PRO_EXT_IDX && off <= A2F_PRO_EXT_STAT) {
        (void)a2f_pro_port_write(&c->pro, off, v);
    }
}

static int capture(coproc_t *c, uint16_t addr, uint8_t data)
{
    a2f_tap_pins_t p;
    memset(&p, 0, sizeof(p));
    p.addr = addr;
    p.data = data;
    p.rw_pin = A2F_RW_PIN_WRITE;
    return a2f_mmio_sample(&c->tap, &p, 0u);
}

int main(void)
{
    coproc_t c;
    a2f_guest_bus_t gbus;
    a2f_guest_t g;
    a2f_guest_status_t st;
    a2f_tap_record_t recs[64];
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    a2f_pro_sdk_counters_t ctr;
    uint8_t buf[32];
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint32_t crc = 0u;
    uint8_t got;
    long n;
    int i;

    memset(&c, 0, sizeof(c));
    c.bank = 0u;
    CHECK(a2f_mmio_init(&c.tap, c.ring, 256u) == 0);
    CHECK(a2f_pro_init(&c.pro, NULL) == 0);

    gbus.ctx = &c;
    gbus.peek = mux_read;
    gbus.poke = mux_write;

    /* -- tap SDK through the single-slot window ------------------- */
    CHECK(a2f_guest_init(&g, &gbus, 4u) == A2F_GUEST_OK);
    CHECK(c.bank == 0u); /* the adapter selected the tap page */
    CHECK(a2f_guest_id(&g) == A2F_MMIO_ID_VALUE);
    CHECK(in_window((uint16_t)(g.base + A2F_MMIO_ID)));
    CHECK(a2f_guest_arm(&g) == A2F_GUEST_OK);

    for (i = 0; i < 50; i++) {
        CHECK(capture(&c, (uint16_t)(0x2000u + 4u * (uint16_t)i),
                      (uint8_t)i) == 1);
    }
    CHECK(a2f_mmio_count(&c.tap) == 50u);
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK);
    CHECK(st.count == 50u);
    CHECK(st.overflow == 0u);
    n = a2f_guest_drain(&g, recs, 64u);
    CHECK(n == 50);
    CHECK(recs[0].address == 0x2000u);
    CHECK(recs[0].data == 0u);
    CHECK((recs[0].flags & A2F_FLAG_WRITE) != 0u);

    /* -- proactive SDK through the same window -------------------- */
    io.ctx = &c;
    io.read = mux_read;
    io.write = mux_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 1u);
    CHECK(c.bank == 1u); /* the adapter selected the proactive page */
    /* A2-1931: #19 contract (A2-1911) commits only a complete sequential
     * publication, so arm exactly the 32 bytes published below. */
    CHECK(a2fpga_proactive_arm(&s, 0x4000u, 32u) == A2F_PRO_SDK_OK);

    for (i = 0; i < 32; i++) {
        buf[i] = (uint8_t)(i * 7u + 1u);
        CHECK(a2f_pro_bus_write(&c.pro, (uint16_t)(0x4000u + (uint16_t)i),
                                buf[i], A2F_PRO_FLAG_WRITE) == A2F_PRO_EV_ACCEPTED);
        CHECK(a2f_pro_cycle(&c.pro) == 1);
    }
    CHECK(a2fpga_proactive_query(&s, &crc, dirty) == A2F_PRO_SDK_OK);
    CHECK(crc == a2f_pro_crc32(buf, 32u));
    CHECK(dirty[0] == 0x01u); /* only the first 64-byte grain was written */
    for (i = 1; i < (int)A2F_PRO_SDK_DIRTY_REGS; i++) {
        CHECK(dirty[i] == 0u);
    }

    /* -- interleave: the tap helper must still find its page ------- */
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK);
    CHECK(c.bank == 0u);
    CHECK(st.count == 50u);
    CHECK(a2f_guest_id(&g) == A2F_MMIO_ID_VALUE);

    /* -- and the proactive SDK finds its page again ---------------- */
    CHECK(a2f_pro_sdk_counters(&s, &ctr) == A2F_PRO_SDK_OK);
    CHECK(c.bank == 1u);
    CHECK(ctr.moved == 32u);
    CHECK(ctr.hits == 32u);
    CHECK(ctr.range == 0u);
    CHECK(ctr.drops == 0u);

    /* -- fail-closed behaviour of the mux model -------------------- */
    CHECK(mux_read(&c, (uint16_t)(WIN_BASE + 0x00u)) == 0x00u);
    CHECK(c.last_oe == 0); /* bank-1 unmapped offset */
    CHECK(mux_read(&c, (uint16_t)(WIN_BASE + 0x0Du)) == 0x00u); /* EXT_DATA has no index yet */
    mux_write(&c, (uint16_t)(WIN_BASE + 0x0Fu), 0x02u);
    CHECK(c.bank == 1u);
    CHECK(mux_read(&c, (uint16_t)(WIN_BASE + 0x30u)) == 0x00u);
    CHECK(c.last_oe == 0); /* $C0F0: outside slot 4 */
    CHECK(mux_read(&c, (uint16_t)0xC0D0u) == 0x00u);
    CHECK(c.last_oe == 0); /* slot 5: never decoded */
    mux_write(&c, (uint16_t)0xC0D0u, 0xAAu);
    CHECK(c.bank == 1u); /* a slot-5 write cannot touch the bank */
    mux_write(&c, (uint16_t)(WIN_BASE + 0x0Fu), A2F_PRO_EXT_BANK_TAP);
    CHECK(c.bank == 0u);
    got = mux_read(&c, (uint16_t)(WIN_BASE + A2F_MMIO_ID));
    CHECK(got == A2F_MMIO_ID_VALUE);
    CHECK(c.last_oe == 1);

    printf("test_a2fpga_coproc_window: %d checks, %d failures\n", checks, fails);
    if (fails == 0) {
        printf("test_a2fpga_coproc_window: PASS (both SDKs through one window)\n");
        return 0;
    }
    return 1;
}

/*
 * test_a2fpga_tap_guest.c — HOST tests for the A2-1871 tap MMIO wrapper
 * and 65C02 guest helper, plus the BSRAM packing/capture-window study
 * and the C-vs-RTL golden vectors.
 *
 * The fake bus routes the guest helper's peek/poke straight into the C
 * register model (src/a2fpga_tap_mmio.c), so the guest code under test is
 * the same code that compiles for 65C02. --emit-mmio-vectors writes the
 * register/sample/drain vectors that rtl/tb_a2fpga_tap_mmio.v replays for
 * bit-for-bit C-vs-RTL parity.
 */
#define VR_EMU_6502_STATIC
#include "vrEmu6502.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a2fpga_passive_tap.h"
#include "a2fpga_replay.h"
#include "a2fpga_tap_guest.h"
#include "a2fpga_tap_mmio.h"
#include "vr6502_fixture.h"

static int failures;
static int checks;

#define CHECK(cond, msg)                                                \
    do {                                                                \
        checks++;                                                       \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));      \
        }                                                               \
    } while (0)

/* ------------------------------------------------------------------ */
/* Fake bus: guest peek/poke -> C register model                       */
/* ------------------------------------------------------------------ */

typedef struct {
    a2f_mmio_t mmio;
    uint16_t   base;
    int        no_card; /* return 0 for every read (missing card) */
} fake_t;

static uint8_t fake_peek(void *ctx, uint16_t addr)
{
    fake_t *f = (fake_t *)ctx;
    if (f->no_card) {
        return 0u;
    }
    if (addr < f->base || addr >= (uint16_t)(f->base + A2F_MMIO_WINDOW_SIZE)) {
        return 0u; /* fail-closed: only the slot window answers */
    }
    return a2f_mmio_read(&f->mmio, (uint8_t)(addr - f->base));
}

static void fake_poke(void *ctx, uint16_t addr, uint8_t val)
{
    fake_t *f = (fake_t *)ctx;
    if (f->no_card) {
        return;
    }
    if (addr < f->base || addr >= (uint16_t)(f->base + A2F_MMIO_WINDOW_SIZE)) {
        return;
    }
    a2f_mmio_write(&f->mmio, (uint8_t)(addr - f->base), val);
}

static void fake_setup(fake_t *f, a2f_tap_record_t *ring, size_t cap,
                       uint8_t slot)
{
    memset(f, 0, sizeof(*f));
    (void)a2f_mmio_init(&f->mmio, ring, cap);
    f->base = (uint16_t)(A2F_MMIO_SLOT_BASE + A2F_MMIO_SLOT_STRIDE * slot);
    f->no_card = 0;
}

static a2f_guest_bus_t fake_bus(fake_t *f)
{
    a2f_guest_bus_t b;
    b.ctx = f;
    b.peek = fake_peek;
    b.poke = fake_poke;
    return b;
}

/* ------------------------------------------------------------------ */
/* Sample helpers                                                      */
/* ------------------------------------------------------------------ */

static a2f_tap_pins_t make_pins(uint16_t addr, uint8_t data, int write)
{
    a2f_tap_pins_t p;
    memset(&p, 0, sizeof(p));
    p.addr = addr;
    p.data = data;
    p.rw_pin = write ? A2F_RW_PIN_WRITE : A2F_RW_PIN_READ;
    p.ioselect = (uint8_t)((addr >= 0xC000u && addr <= 0xCFFFu) ? 1 : 0);
    p.devsel = (uint8_t)((addr >= 0xC400u && addr <= 0xC4FFu) ? 1 : 0);
    return p;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static void test_init(void)
{
    static a2f_tap_record_t ring[64];
    fake_t f;
    a2f_guest_t g;
    a2f_guest_bus_t bus;
    uint8_t slot;

    printf("-- init / card identity\n");
    for (slot = 0; slot < 8u; slot++) {
        a2f_guest_t gs;
        fake_setup(&f, ring, 64u, slot);
        bus = fake_bus(&f);
        CHECK(a2f_guest_init(&gs, &bus, slot) == A2F_GUEST_OK, "init slot");
        CHECK(gs.base == (uint16_t)(0xC080u + 16u * slot), "base address");
        CHECK(a2f_guest_id(&gs) == A2F_MMIO_ID_VALUE, "card id");
    }
    fake_setup(&f, ring, 64u, 4u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(&g, &bus, 8u) == A2F_GUEST_ERR_SLOT, "slot 8 rejected");
    /* A guest bound to the wrong window sees no card (fail-closed). */
    CHECK(a2f_guest_init(&g, &bus, 0u) == A2F_GUEST_ERR_CARD,
          "wrong window fails closed");
    fake_setup(&f, ring, 64u, 0u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(&g, &bus, 0u) == A2F_GUEST_OK, "slot 0 ok");
    fake_setup(&f, ring, 64u, 4u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(NULL, &bus, 0u) == A2F_GUEST_ERR_ARG, "null guest");
    CHECK(a2f_guest_init(&g, NULL, 0u) == A2F_GUEST_ERR_ARG, "null bus");
    f.no_card = 1;
    CHECK(a2f_guest_init(&g, &bus, 4u) == A2F_GUEST_ERR_CARD,
          "missing card fails closed");
    f.no_card = 0;
}

static void test_filter_arm(void)
{
    static a2f_tap_record_t ring[64];
    fake_t f;
    a2f_guest_t g;
    a2f_guest_bus_t bus;
    a2f_guest_filter_t filt;
    a2f_guest_status_t st;

    printf("-- filter programming / arm\n");
    fake_setup(&f, ring, 64u, 4u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(&g, &bus, 4u) == A2F_GUEST_OK, "init");

    memset(&filt, 0, sizeof(filt));
    filt.addr_en = 1;
    filt.addr_lo = 0x0300u;
    filt.addr_hi = 0x03FFu;
    filt.rw_mode = (uint8_t)A2F_TAP_RW_WRITE_ONLY;
    filt.slot_mode = (uint8_t)A2F_TAP_SLOT_IO;
    filt.slot = 4u;
    filt.req_mask = A2F_FLAG_IOSEL;
    filt.req_value = A2F_FLAG_IOSEL;
    filt.trig_mode = (uint8_t)A2F_TRIG_WINDOW;
    filt.trig_mask = A2F_FLAG_IRQ;
    filt.trig_value = A2F_FLAG_IRQ;
    filt.window = 5u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_OK, "set filter");

    /* Register readback via the model mirrors the guest writes. */
    CHECK(a2f_mmio_read(&f.mmio, A2F_MMIO_ADDR_LO) == 0x00u, "addr lo");
    CHECK(a2f_mmio_read(&f.mmio, A2F_MMIO_ADDR_HI) == 0x03u, "addr hi");
    CHECK(a2f_mmio_read(&f.mmio, A2F_MMIO_SLOT) == 4u, "slot reg");
    CHECK((a2f_mmio_read(&f.mmio, A2F_MMIO_FILT) &
           (A2F_MMIO_FILT_RW_MASK | A2F_MMIO_FILT_ADDR_EN)) ==
              ((2u << A2F_MMIO_FILT_RW_SHIFT) | A2F_MMIO_FILT_ADDR_EN),
          "filt rw+addr");
    CHECK(a2f_mmio_read(&f.mmio, A2F_MMIO_REQ_MASK) == A2F_FLAG_IOSEL,
          "req mask");
    CHECK(a2f_mmio_read(&f.mmio, A2F_MMIO_WINDOW_LO) == 5u, "window lo");
    CHECK(a2f_mmio_read(&f.mmio, A2F_MMIO_WINDOW_HI) == 0u, "window hi");

    CHECK(a2f_guest_arm(&g) == A2F_GUEST_OK, "arm");
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "status");
    CHECK(st.armed == 1u && st.count == 0u, "armed empty");

    /* Reserved encodings and bad slots fail closed before any write. */
    filt.rw_mode = 3u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_ERR_FILTER,
          "reserved rw rejected");
    filt.rw_mode = 0u;
    filt.slot_mode = 4u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_ERR_FILTER,
          "reserved slot mode rejected");
    filt.slot_mode = 0u;
    filt.trig_mode = 4u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_ERR_FILTER,
          "reserved trigger rejected");
    filt.trig_mode = (uint8_t)A2F_TRIG_PRE;
    filt.trig_mask = 0u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_ERR_FILTER,
          "pre-trigger without mask rejected");
    filt.trig_mask = A2F_FLAG_IRQ; /* earlier filter had IRQ mask */
    filt.trig_mode = 0u;
    filt.slot_any = 0u;
    filt.slot = 9u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_ERR_SLOT,
          "slot 9 rejected");
    filt.slot = 4u;
    filt.addr_lo = 0x0400u;
    filt.addr_hi = 0x0300u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_ERR_FILTER,
          "inverted range rejected");
    filt.addr_en = 0;
    filt.addr_lo = 0u;
    filt.addr_hi = 0u;
    filt.trig_mode = (uint8_t)A2F_TRIG_ONLY;
    filt.trig_mask = 0u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_ERR_FILTER,
          "trigger-only without mask rejected");
}

static void test_capture_drain(void)
{
    static a2f_tap_record_t ring[64];
    static a2f_tap_record_t drained[64];
    fake_t f;
    a2f_guest_t g;
    a2f_guest_bus_t bus;
    a2f_guest_status_t st;
    const a2f_tap_t *tap;
    size_t i;
    long n;

    printf("-- capture / drain parity with the tap model\n");
    fake_setup(&f, ring, 64u, 4u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(&g, &bus, 4u) == A2F_GUEST_OK, "init");
    CHECK(a2f_guest_arm(&g) == A2F_GUEST_OK, "arm");
    for (i = 0; i < 10u; i++) {
        a2f_tap_pins_t p = make_pins((uint16_t)(0x1000u + i), (uint8_t)i, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "status");
    CHECK(st.count == 10u && st.captured == 10u && st.filtered == 0u,
          "counts");
    CHECK(st.overflow == 0u && st.overflow_sticky == 0u, "no overflow");
    n = a2f_guest_drain(&g, drained, 64u);
    CHECK(n == 10, "drain count");
    tap = a2f_mmio_tap(&f.mmio);
    for (i = 0; i < 10u; i++) {
        a2f_tap_record_t rec;
        CHECK(a2f_tap_get(tap, i, &rec) == 0, "tap get");
        CHECK(drained[i].cycle == rec.cycle && drained[i].address == rec.address &&
                  drained[i].data == rec.data && drained[i].flags == rec.flags,
              "drain record parity");
    }
    /* A second drain starts again from the oldest record. */
    n = a2f_guest_drain(&g, drained, 3u);
    CHECK(n == 3, "partial drain count");
    CHECK(drained[0].address == 0x1000u, "partial drain oldest");
}

static void test_overflow(void)
{
    static a2f_tap_record_t ring[8];
    static a2f_tap_record_t drained[8];
    fake_t f;
    a2f_guest_t g;
    a2f_guest_bus_t bus;
    a2f_guest_status_t st;
    size_t i;
    long n;

    printf("-- overflow / sticky / reset\n");
    fake_setup(&f, ring, 8u, 4u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(&g, &bus, 4u) == A2F_GUEST_OK, "init");
    CHECK(a2f_guest_arm(&g) == A2F_GUEST_OK, "arm");
    for (i = 0; i < 100u; i++) {
        a2f_tap_pins_t p = make_pins((uint16_t)(0x1000u + i), (uint8_t)i, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "status");
    CHECK(st.count == 8u && st.ring_full == 1u, "full ring");
    CHECK(st.overflow == 92u && st.overflow_sticky == 1u, "overflow sticky");
    CHECK(st.have_evicted == 1u, "evicted");
    CHECK(a2f_guest_clear_overflow(&g) == A2F_GUEST_OK, "clear sticky");
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "status 2");
    CHECK(st.overflow_sticky == 0u && st.overflow == 92u,
          "sticky cleared, counter kept");
    n = a2f_guest_drain(&g, drained, 8u);
    CHECK(n == 8, "drain 8");
    CHECK(drained[0].address == 0x1000u + 92u, "oldest survivor");
    CHECK(drained[7].address == 0x1000u + 99u, "newest survivor");
    CHECK(a2f_guest_reset(&g) == A2F_GUEST_OK, "reset");
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "status 3");
    CHECK(st.count == 0u && st.armed == 0u && st.overflow == 0u,
          "reset clears ring");
    CHECK(a2f_guest_drain(&g, NULL, 8u) == 0, "empty drain ok");
}

static void test_pre_mode(void)
{
    static a2f_tap_record_t ring[64];
    fake_t f;
    a2f_guest_t g;
    a2f_guest_bus_t bus;
    a2f_guest_filter_t filt;
    a2f_guest_status_t st;
    size_t i;

    printf("-- A2F_TRIG_PRE guest status bits\n");
    fake_setup(&f, ring, 64u, 4u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(&g, &bus, 4u) == A2F_GUEST_OK, "init");
    memset(&filt, 0, sizeof(filt));
    filt.trig_mode = (uint8_t)A2F_TRIG_PRE;
    filt.trig_mask = A2F_FLAG_IRQ;
    filt.trig_value = A2F_FLAG_IRQ;
    filt.window = 1u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_OK, "pre filter");
    CHECK(a2f_guest_arm(&g) == A2F_GUEST_OK, "pre arm");
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "pre status 0");
    CHECK(st.triggered == 0u && st.frozen == 0u, "pre idle");
    for (i = 0u; i < 2u; i++) {
        a2f_tap_pins_t p = make_pins((uint16_t)(0x1000u + i), (uint8_t)i, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "pre status 1");
    CHECK(st.count == 2u && st.triggered == 0u && st.frozen == 0u,
          "pre rolling");
    {
        a2f_tap_pins_t p = make_pins(0x1002u, 2u, 0);
        p.irq = 1u;
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "pre status 2");
    CHECK(st.count == 3u && st.triggered == 1u && st.frozen == 0u,
          "pre triggered, post window open");
    {
        a2f_tap_pins_t p = make_pins(0x1003u, 3u, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "pre status 3");
    CHECK(st.count == 4u && st.triggered == 1u && st.frozen == 1u,
          "pre post window froze");
    {
        a2f_tap_pins_t p = make_pins(0x1004u, 4u, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "pre status 4");
    CHECK(st.count == 4u && st.filtered == 1u,
          "pre frozen sample filtered");
}

static void test_filter_select(void)
{
    static a2f_tap_record_t ring[64];
    static a2f_tap_record_t drained[64];
    fake_t f;
    a2f_guest_t g;
    a2f_guest_bus_t bus;
    a2f_guest_filter_t filt;
    a2f_guest_status_t st;
    size_t i, expect = 0u;
    long n;

    printf("-- guest filter selectivity (read-only slot 4 I/O)\n");
    fake_setup(&f, ring, 64u, 4u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(&g, &bus, 4u) == A2F_GUEST_OK, "init");
    memset(&filt, 0, sizeof(filt));
    filt.rw_mode = (uint8_t)A2F_TAP_RW_READ_ONLY;
    filt.slot_mode = (uint8_t)A2F_TAP_SLOT_IO;
    filt.slot = 4u;
    CHECK(a2f_guest_set_filter(&g, &filt) == A2F_GUEST_OK, "filter");
    CHECK(a2f_guest_arm(&g) == A2F_GUEST_OK, "arm");
    for (i = 0; i < 32u; i++) {
        uint16_t addr;
        int write = (int)(i % 2u);
        a2f_tap_pins_t p;
        switch (i % 4u) {
        case 0u: addr = 0xC0C0u; break; /* slot 4 I/O */
        case 1u: addr = 0xC0D0u; break; /* slot 5 I/O */
        case 2u: addr = 0xC400u; break; /* slot 4 ROM */
        default: addr = 0x2000u; break;
        }
        p = make_pins(addr, (uint8_t)i, write);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
        if (!write && addr >= 0xC0C0u && addr <= 0xC0CFu) {
            expect++;
        }
    }
    CHECK(a2f_guest_status(&g, &st) == A2F_GUEST_OK, "status");
    CHECK(st.count == expect && st.captured == expect, "selection count");
    CHECK(st.filtered == 32u - expect, "filtered count");
    n = a2f_guest_drain(&g, drained, 64u);
    CHECK(n == (long)expect, "drain selection");
    for (i = 0; i < (size_t)n; i++) {
        CHECK(drained[i].address >= 0xC0C0u && drained[i].address <= 0xC0CFu,
              "drained slot 4 only");
        CHECK((drained[i].flags & A2F_FLAG_WRITE) == 0u, "drained reads only");
    }
}

static void test_bounds(void)
{
    static a2f_tap_record_t ring[4];
    fake_t f;
    a2f_guest_t g;
    a2f_guest_bus_t bus;
    a2f_tap_pins_t p;

    printf("-- bounds / fail-closed\n");
    fake_setup(&f, ring, 4u, 4u);
    bus = fake_bus(&f);
    CHECK(a2f_guest_init(&g, &bus, 4u) == A2F_GUEST_OK, "init");
    CHECK(a2f_guest_arm(&g) == A2F_GUEST_OK, "arm");
    p = make_pins(0x1000u, 1u, 0);
    (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    CHECK(a2f_guest_drain(&g, NULL, 4u) == A2F_GUEST_ERR_BOUNDS,
          "null buffer with records rejected");
    CHECK(a2f_guest_drain(NULL, NULL, 0u) == A2F_GUEST_ERR_ARG, "null guest");
    /* A disarmed wrapper drops samples silently. */
    CHECK(a2f_guest_reset(&g) == A2F_GUEST_OK, "reset");
    (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    CHECK(a2f_mmio_count(&f.mmio) == 0u, "disarmed sample dropped");
    /* The model itself rejects out-of-window offsets. */
    CHECK(a2f_mmio_read(&f.mmio, 0x10u) == 0u, "offset 16 reads 0");
    a2f_mmio_write(&f.mmio, 0x10u, 0xFFu); /* must not crash */
    CHECK(1, "offset 16 write ignored");
}

/* ------------------------------------------------------------------ */
/* Golden vectors for the RTL testbench                                */
/* ------------------------------------------------------------------ */

static int emit_mmio_vectors(const char *path)
{
    static a2f_tap_record_t ring[16];
    fake_t f;
    a2f_guest_t g;
    a2f_guest_bus_t bus;
    FILE *fp = fopen(path, "w");
    size_t i;
    long n;
    static a2f_tap_record_t drained[16];

    if (fp == NULL) {
        return -1;
    }
    fake_setup(&f, ring, 16u, 4u);
    bus = fake_bus(&f);
    (void)a2f_guest_init(&g, &bus, 4u);

    fprintf(fp, "A2FPGA_TAP_MMIO_VECTORS 1\n");
    /* Program: read-only, slot 4 I/O (addr range disabled). All values
     * are decimal so the Verilog testbench can parse them with %d. */
    fprintf(fp, "W 4 0\n");
    fprintf(fp, "W 5 0\n");
    fprintf(fp, "W 7 4\n");
    fprintf(fp, "W 6 5\n"); /* rw=1(read-only), slot=1(IO), addr_en=0 */
    a2f_mmio_write(&f.mmio, A2F_MMIO_ADDR_LO, 0u);
    a2f_mmio_write(&f.mmio, A2F_MMIO_ADDR_HI, 0u);
    a2f_mmio_write(&f.mmio, A2F_MMIO_SLOT, 4u);
    a2f_mmio_write(&f.mmio, A2F_MMIO_FILT, 5u);
    fprintf(fp, "W 0 1\n"); /* ARM */
    a2f_mmio_write(&f.mmio, A2F_MMIO_CTRL, A2F_MMIO_CTRL_ARM);
    fprintf(fp, "R 1 1\n");  /* STATUS: ARMED */
    fprintf(fp, "R 2 84\n"); /* ID 0x54 */
    fprintf(fp, "R 3 20\n"); /* CAPS: v1 << 4 | log2(16)=4 */

    /* 8 samples: alternate captured slot-4 reads and filtered events. */
    for (i = 0; i < 8u; i++) {
        uint16_t addr;
        int write = (int)(i % 2u);
        a2f_tap_pins_t p;
        switch (i % 4u) {
        case 0u: addr = 0xC0C0u; break;
        case 1u: addr = 0xC0D0u; break;
        case 2u: addr = 0x0300u; break;
        default: addr = 0x2000u; break;
        }
        p = make_pins(addr, (uint8_t)(0xA0u + i), write);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
        fprintf(fp, "S %u %u %u %u %u %u %u %u\n",
                (unsigned)(i * 3u), (unsigned)addr, (unsigned)(0xA0u + i),
                (unsigned)(write ? 0u : 1u), (unsigned)p.ioselect,
                (unsigned)p.devsel, (unsigned)p.irq, (unsigned)p.res);
    }
    fprintf(fp, "R 1 1\n"); /* still armed, no overflow */
    /* Drain: expect 4 captured records x 8 bytes = 32 bytes. */
    n = a2f_guest_drain(&g, drained, 16u);
    fprintf(fp, "D %u\n", (unsigned)n);
    for (i = 0; i < (size_t)n; i++) {
        uint8_t b[8];
        unsigned k;
        b[0] = (uint8_t)(drained[i].cycle & 0xFFu);
        b[1] = (uint8_t)((drained[i].cycle >> 8) & 0xFFu);
        b[2] = (uint8_t)((drained[i].cycle >> 16) & 0xFFu);
        b[3] = (uint8_t)((drained[i].cycle >> 24) & 0xFFu);
        b[4] = (uint8_t)(drained[i].address & 0xFFu);
        b[5] = (uint8_t)((drained[i].address >> 8) & 0xFFu);
        b[6] = drained[i].data;
        b[7] = drained[i].flags;
        for (k = 0; k < 8u; k++) {
            fprintf(fp, "B %u\n", (unsigned)b[k]);
        }
    }
    /* A2-3799: PRE-mode golden scenario (rolling -> trigger -> post ->
     * freeze). The RTL testbench replays the same writes/samples/reads
     * and must match STATUS.TRIGGERED/FROZEN (0x10/0x20) and drain bytes. */
    a2f_mmio_write(&f.mmio, A2F_MMIO_CTRL, A2F_MMIO_CTRL_RING_RESET);
    fprintf(fp, "W 0 4\n"); /* RING_RESET */
    a2f_mmio_write(&f.mmio, A2F_MMIO_FILT, 192u); /* trig_mode=PRE */
    fprintf(fp, "W 6 192\n");
    a2f_mmio_write(&f.mmio, A2F_MMIO_REQ_MASK, 0u);
    fprintf(fp, "W 8 0\n");
    a2f_mmio_write(&f.mmio, A2F_MMIO_REQ_VALUE, 0u);
    fprintf(fp, "W 9 0\n");
    a2f_mmio_write(&f.mmio, A2F_MMIO_TRIG_MASK, A2F_FLAG_IRQ);
    fprintf(fp, "W 10 4\n");
    a2f_mmio_write(&f.mmio, A2F_MMIO_TRIG_VALUE, A2F_FLAG_IRQ);
    fprintf(fp, "W 11 4\n");
    a2f_mmio_write(&f.mmio, A2F_MMIO_WINDOW_LO, 1u);
    fprintf(fp, "W 12 1\n");
    a2f_mmio_write(&f.mmio, A2F_MMIO_WINDOW_HI, 0u);
    fprintf(fp, "W 13 0\n");
    a2f_mmio_write(&f.mmio, A2F_MMIO_CTRL, A2F_MMIO_CTRL_ARM);
    fprintf(fp, "W 0 1\n");
    fprintf(fp, "R 1 1\n"); /* armed, not triggered */

    {
        static const uint16_t pre_addrs[2] = {0x1000u, 0x1001u};
        for (i = 0; i < 2u; i++) {
            a2f_tap_pins_t p = make_pins(pre_addrs[i], (uint8_t)(i + 1u), 0);
            (void)a2f_mmio_sample(&f.mmio, &p, 0u);
            fprintf(fp, "S %u %u %u %u %u %u %u %u\n",
                    (unsigned)(100u + i), (unsigned)pre_addrs[i],
                    (unsigned)(i + 1u), 1u, (unsigned)p.ioselect,
                    (unsigned)p.devsel, (unsigned)p.irq, (unsigned)p.res);
        }
    }
    fprintf(fp, "R 1 1\n"); /* rolling pre-history, not triggered */
    {
        a2f_tap_pins_t p = make_pins(0x1002u, 3u, 0);
        p.irq = 1u;
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
        fprintf(fp, "S 102 %u 3 1 %u %u %u %u\n", (unsigned)p.addr,
                (unsigned)p.ioselect, (unsigned)p.devsel, (unsigned)p.irq,
                (unsigned)p.res);
    }
    fprintf(fp, "R 1 17\n"); /* ARMED | TRIGGERED */
    {
        a2f_tap_pins_t p = make_pins(0x1003u, 4u, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
        fprintf(fp, "S 103 %u 4 1 %u %u %u %u\n", (unsigned)p.addr,
                (unsigned)p.ioselect, (unsigned)p.devsel, (unsigned)p.irq,
                (unsigned)p.res);
    }
    fprintf(fp, "R 1 49\n"); /* ARMED | TRIGGERED | FROZEN */
    {
        a2f_tap_pins_t p = make_pins(0x1004u, 5u, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
        fprintf(fp, "S 104 %u 5 1 %u %u %u %u\n", (unsigned)p.addr,
                (unsigned)p.ioselect, (unsigned)p.devsel, (unsigned)p.irq,
                (unsigned)p.res);
    }
    fprintf(fp, "R 1 49\n"); /* still frozen */
    n = a2f_guest_drain(&g, drained, 16u);
    fprintf(fp, "D %u\n", (unsigned)n);
    for (i = 0; i < (size_t)n; i++) {
        uint8_t b[8];
        unsigned k;
        b[0] = (uint8_t)(drained[i].cycle & 0xFFu);
        b[1] = (uint8_t)((drained[i].cycle >> 8) & 0xFFu);
        b[2] = (uint8_t)((drained[i].cycle >> 16) & 0xFFu);
        b[3] = (uint8_t)((drained[i].cycle >> 24) & 0xFFu);
        b[4] = (uint8_t)(drained[i].address & 0xFFu);
        b[5] = (uint8_t)((drained[i].address >> 8) & 0xFFu);
        b[6] = drained[i].data;
        b[7] = drained[i].flags;
        for (k = 0; k < 8u; k++) {
            fprintf(fp, "B %u\n", (unsigned)b[k]);
        }
    }
    fclose(fp);
    return 0;
}

static int check_mmio_vectors(const char *path)
{
    FILE *fp = fopen(path, "r");
    char line[128];
    static a2f_tap_record_t ring[16];
    fake_t f;
    int in = 0;

    if (fp == NULL) {
        return -1;
    }
    if (fgets(line, sizeof(line), fp) == NULL ||
        strncmp(line, "A2FPGA_TAP_MMIO_VECTORS 1", 25) != 0) {
        fclose(fp);
        return -2;
    }
    fake_setup(&f, ring, 16u, 4u);
    while (fgets(line, sizeof(line), fp) != NULL) {
        unsigned off, val, addr, data, rw, io, dev, irq, res, cyc;
        if (line[0] == 'W' && line[1] == ' ') {
            if (sscanf(line, "W %u %u", &off, &val) == 2) {
                a2f_mmio_write(&f.mmio, (uint8_t)off, (uint8_t)val);
            }
        } else if (line[0] == 'R' && line[1] == ' ') {
            if (sscanf(line, "R %u %u", &off, &val) == 2) {
                CHECK(a2f_mmio_read(&f.mmio, (uint8_t)off) == (uint8_t)val,
                      "vector register read");
            }
        } else if (line[0] == 'S' && line[1] == ' ') {
            a2f_tap_pins_t p;
            if (sscanf(line, "S %u %u %u %u %u %u %u %u", &cyc, &addr, &data,
                       &rw, &io, &dev, &irq, &res) == 8) {
                memset(&p, 0, sizeof(p));
                p.addr = (uint16_t)addr;
                p.data = (uint8_t)data;
                p.rw_pin = (uint8_t)rw;
                p.ioselect = (uint8_t)io;
                p.devsel = (uint8_t)dev;
                p.irq = (uint8_t)irq;
                p.res = (uint8_t)res;
                (void)a2f_mmio_sample(&f.mmio, &p, 0u);
            }
        } else if (line[0] == 'D' && line[1] == ' ') {
            unsigned count;
            unsigned k;
            if (sscanf(line, "D %u", &count) == 1) {
                a2f_mmio_write(&f.mmio, A2F_MMIO_IDX, A2F_MMIO_DRAIN_START);
                for (k = 0; k < count; k++) {
                    unsigned expected;
                    if (fgets(line, sizeof(line), fp) == NULL ||
                        sscanf(line, "B %u", &expected) != 1) {
                        CHECK(0, "vector drain byte missing");
                        break;
                    }
                    CHECK(a2f_mmio_read(&f.mmio, A2F_MMIO_DATA) ==
                              (uint8_t)expected,
                          "vector drain byte");
                }
            }
        }
    }
    (void)in;
    fclose(fp);
    return 0;
}

/* ------------------------------------------------------------------ */
/* BSRAM packing & capture-window study                                */
/* ------------------------------------------------------------------ */

static long read_file(const char *path, uint8_t *buf, size_t cap)
{
    FILE *fp = fopen(path, "rb");
    long n;
    if (fp == NULL) {
        return -1;
    }
    n = (long)fread(buf, 1u, cap, fp);
    fclose(fp);
    return n;
}

/* Long mixed-I/O 65C02 program for the study: each loop touches a slot
 * I/O address ($C0C0), a softswitch ($C000), slot ROM ($C100), and RAM. */
static const uint8_t g_study_prog[] = {
    0xAD, 0xC0, 0xC0, /* $0306 LDA $C0C0 */
    0x8D, 0x00, 0x20, /* $0309 STA $2000 */
    0xAD, 0x00, 0xC0, /* $030C LDA $C000 */
    0x8D, 0x10, 0x20, /* $030F STA $2010 */
    0xAD, 0x00, 0xC1, /* $0312 LDA $C100 */
    0x8D, 0x20, 0x20, /* $0315 STA $2020 */
    0x4C, 0x06, 0x03  /* $0318 JMP $0306 */
};

typedef struct {
    uint32_t cycles;
    uint32_t io;    /* $C000-$CFFF */
    uint32_t slot;  /* $C080-$C0FF */
} study_counts_t;

static study_counts_t g_study;
static uint8_t g_study_mem[65536];

static uint8_t study_read(uint16_t addr, bool isDbg)
{
    if (!isDbg) {
        g_study.cycles++;
        if (addr >= 0xC000u && addr <= 0xCFFFu) {
            g_study.io++;
        }
        if (addr >= 0xC080u && addr <= 0xC0FFu) {
            g_study.slot++;
        }
    }
    if ((addr & 0xFF00u) == 0xC000u) {
        return (addr == 0xC000u) ? 0xB3u : 0x00u;
    }
    return g_study_mem[addr];
}

static void study_write(uint16_t addr, uint8_t val)
{
    if (!((addr & 0xF000u) == 0xC000u)) {
        g_study_mem[addr] = val;
    }
}

static void study_run(study_counts_t *c, uint32_t ticks)
{
    VrEmu6502 *cpu;
    uint32_t i;

    memset(g_study_mem, 0, sizeof(g_study_mem));
    memset(c, 0, sizeof(*c));
    g_study = *c;
    cpu = vrEmu6502New(CPU_W65C02, study_read, study_write);
    vrEmu6502SetPC(cpu, vr6502_fixture_load(g_study_mem, 0x0300,
                                            g_study_prog, sizeof(g_study_prog)));
    for (i = 0; i < ticks; i++) {
        vrEmu6502Tick(cpu);
    }
    vrEmu6502Destroy(cpu);
    *c = g_study;
}

static void packing_study(const char *const *corpus, size_t corpus_n)
{
    static const uint32_t ring_sizes[] = {1024u, 1728u};
    static uint8_t buf[1u << 20];
    study_counts_t sc;
    size_t ci;
    uint64_t corpus_records = 0u, corpus_io = 0u, corpus_slot = 0u;
    double rate_all, rate_io, rate_slot;
    double rates[3];
    const char *names[3] = {"all-bus", "io-only", "slot-only"};
    size_t c, r;

    printf("== A2-1871 packing / capture-window study ==\n");
    study_run(&sc, 200000u);
    rate_all = 1.0;
    rate_io = (sc.cycles != 0u) ? (double)sc.io / (double)sc.cycles : 0.0;
    rate_slot = (sc.cycles != 0u) ? (double)sc.slot / (double)sc.cycles : 0.0;
    printf("trace=mixed-io cycles=%u io=%u (%.4f) slot=%u (%.4f)\n",
           (unsigned)sc.cycles, (unsigned)sc.io, rate_io, (unsigned)sc.slot,
           rate_slot);

    for (ci = 0; ci < corpus_n; ci++) {
        long len = read_file(corpus[ci], buf, sizeof(buf));
        a2f_header_t hdr;
        a2f_event_t ev[8192];
        a2f_replay_stats_t stats;
        size_t k;
        if (len <= 0 ||
            a2f_replay_decode(buf, (size_t)len, ev, 8192u, &stats) != 0 ||
            a2f_replay_header(buf, (size_t)len, &hdr) != 0) {
            printf("corpus[%u]: unreadable\n", (unsigned)ci);
            continue;
        }
        for (k = 0; k < (size_t)hdr.recorded; k++) {
            corpus_records++;
            if ((ev[k].flags & A2F_FLAG_IOSEL) != 0u) {
                corpus_io++;
            }
            if (ev[k].address >= 0xC080u && ev[k].address <= 0xC0FFu) {
                corpus_slot++;
            }
        }
    }
    if (corpus_records > 0u) {
        printf("corpus: records=%llu io=%llu (%.4f) slot=%llu (%.4f)\n",
               (unsigned long long)corpus_records,
               (unsigned long long)corpus_io,
               (double)corpus_io / (double)corpus_records,
               (unsigned long long)corpus_slot,
               (double)corpus_slot / (double)corpus_records);
    }

    rates[0] = rate_all;
    rates[1] = rate_io;
    rates[2] = rate_slot;
    for (c = 0; c < 3u; c++) {
        for (r = 0; r < sizeof(ring_sizes) / sizeof(ring_sizes[0]); r++) {
            double recs = (double)ring_sizes[r];
            double cycles = (rates[c] > 0.0) ? recs / rates[c] : 0.0;
            double ms = cycles / 1023.0;
            printf("window ring=%u filter=%s rate=%.4f cycles=%.0f ms=%.3f\n",
                   (unsigned)ring_sizes[r], names[c], rates[c], cycles, ms);
        }
    }
    printf("packing: full8=%u B/%u blk at 1024; delta6=%u B/%u blk; slot4=%u B/%u blk\n",
           (unsigned)(1024u * 8u), (unsigned)((1024u * 8u + 2303u) / 2304u),
           (unsigned)(1024u * 6u), (unsigned)((1024u * 6u + 2303u) / 2304u),
           (unsigned)(1024u * 4u), (unsigned)((1024u * 4u + 2303u) / 2304u));
    printf("packing: full8 max=%u rec, delta6 max=%u rec, slot4 max=%u rec (6 blk = 13824 B)\n",
           (unsigned)(13824u / 8u), (unsigned)(13824u / 6u),
           (unsigned)(13824u / 4u));
}

int main(int argc, char **argv)
{
    static const char *corpus[16];
    size_t corpus_n = 0u;
    int study = 0;
    int i;

    printf("test_a2fpga_tap_guest: A2-1871 HOST MMIO + guest helper\n");
    test_init();
    test_filter_arm();
    test_capture_drain();
    test_overflow();
    test_pre_mode();
    test_filter_select();
    test_bounds();

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--emit-mmio-vectors") == 0 && i + 1 < argc) {
            CHECK(emit_mmio_vectors(argv[++i]) == 0, "emit mmio vectors");
        } else if (strcmp(argv[i], "--check-mmio-vectors") == 0 &&
                   i + 1 < argc) {
            CHECK(check_mmio_vectors(argv[++i]) == 0, "check mmio vectors");
        } else if (strcmp(argv[i], "--packing-study") == 0) {
            study = 1;
        } else if (strcmp(argv[i], "--corpus") == 0 && i + 1 < argc) {
            if (corpus_n < sizeof(corpus) / sizeof(corpus[0])) {
                corpus[corpus_n++] = argv[++i];
            } else {
                i++;
            }
        } else {
            printf("unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (study) {
        packing_study(corpus, corpus_n);
    }
    printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

/*
 * test_a2tapctl_host.c — HOST tests for the a2tapctl 65C02 CLI core
 * (A2-1872). The CLI runs against the C MMIO register model through the
 * same peek/poke seam the 65C02 target uses.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a2fpga_passive_tap.h"
#include "a2fpga_tap_guest.h"
#include "a2fpga_tap_mmio.h"
#include "a2tapctl.h"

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

typedef struct {
    a2f_mmio_t mmio;
    uint16_t   base;
    int        no_card;
} fake_t;

static uint8_t fake_peek(void *ctx, uint16_t addr)
{
    fake_t *f = (fake_t *)ctx;
    if (f->no_card || addr < f->base ||
        addr >= (uint16_t)(f->base + A2F_MMIO_WINDOW_SIZE)) {
        return 0u;
    }
    return a2f_mmio_read(&f->mmio, (uint8_t)(addr - f->base));
}

static void fake_poke(void *ctx, uint16_t addr, uint8_t val)
{
    fake_t *f = (fake_t *)ctx;
    if (f->no_card || addr < f->base ||
        addr >= (uint16_t)(f->base + A2F_MMIO_WINDOW_SIZE)) {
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
}

typedef struct {
    char   buf[16384];
    size_t len;
} cap_t;

static void cap_out(void *ctx, const char *text)
{
    cap_t *c = (cap_t *)ctx;
    size_t n = strlen(text);
    if (c->len + n + 2u < sizeof(c->buf)) {
        memcpy(c->buf + c->len, text, n);
        c->len += n;
        c->buf[c->len++] = '\n';
        c->buf[c->len] = '\0';
    }
}

static int run_cli(fake_t *f, cap_t *c, const char *const *args, int nargs)
{
    a2f_guest_bus_t bus;
    const char *argv[8];
    int i;

    bus.ctx = f;
    bus.peek = fake_peek;
    bus.poke = fake_poke;
    argv[0] = "a2tapctl";
    for (i = 0; i < nargs && i < 7; i++) {
        argv[i + 1] = args[i];
    }
    memset(c, 0, sizeof(*c));
    return a2tapctl_main(nargs + 1, (char **)argv, &bus, cap_out, c);
}

static a2f_tap_pins_t pins(uint16_t addr, uint8_t data, int write)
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

static void test_help_and_errors(void)
{
    static a2f_tap_record_t ring[64];
    fake_t f;
    cap_t c;
    const char *a1[] = {"-h"};
    const char *a2[] = {"-s", "9", "status"};
    const char *a3[] = {"-s"};
    const char *a4[] = {"--bogus"};
    const char *a5[] = {"bogus"};
    const char *a6[] = {"arm", "bad"};
    const char *a7[] = {"drain", "abc"};
    const char *a8[] = {"status", "extra"};
    const char *a9[] = {"a", "b", "c"};

    printf("-- help / argument errors\n");
    fake_setup(&f, ring, 64u, 4u);
    CHECK(run_cli(&f, &c, a1, 1) == 0, "-h rc 0");
    CHECK(strstr(c.buf, "usage: a2tapctl") != NULL, "-h usage text");
    CHECK(run_cli(&f, &c, a2, 3) == 2, "-s 9 rc 2");
    CHECK(strstr(c.buf, "-s needs 0..7") != NULL, "-s 9 message");
    CHECK(run_cli(&f, &c, a3, 1) == 2, "-s missing rc 2");
    CHECK(run_cli(&f, &c, a4, 1) == 2, "unknown option rc 2");
    CHECK(run_cli(&f, &c, a5, 1) == 2, "unknown command rc 2");
    CHECK(run_cli(&f, &c, a6, 2) == 2, "arm bad rc 2");
    CHECK(strstr(c.buf, "arm mode") != NULL, "arm bad message");
    CHECK(run_cli(&f, &c, a7, 2) == 2, "drain abc rc 2");
    CHECK(run_cli(&f, &c, a8, 2) == 2, "status extra rc 2");
    CHECK(run_cli(&f, &c, a9, 3) == 2, "too many args rc 2");
    CHECK(run_cli(&f, &c, NULL, 0) == 2, "no command rc 2");
}

static void test_no_card(void)
{
    static a2f_tap_record_t ring[64];
    fake_t f;
    cap_t c;
    const char *a1[] = {"status"};

    printf("-- missing card\n");
    fake_setup(&f, ring, 64u, 4u);
    f.no_card = 1;
    CHECK(run_cli(&f, &c, a1, 1) == 4, "no card rc 4");
    CHECK(strstr(c.buf, "no A2FPGA tap card") != NULL, "no card message");
}

static void test_status_arm_drain(void)
{
    static a2f_tap_record_t ring[64];
    static a2f_event_t events[64];
    fake_t f;
    cap_t c;
    const char *s[] = {"status"};
    const char *arm[] = {"arm", "all"};
    const char *drain[] = {"drain"};
    const a2f_tap_t *tap;
    size_t i;
    long n;

    printf("-- status / arm / drain parity\n");
    fake_setup(&f, ring, 64u, 4u);
    CHECK(run_cli(&f, &c, s, 1) == 0, "empty status rc 0");
    CHECK(strstr(c.buf, "armed=0 count=0") != NULL, "empty status text");
    CHECK(strstr(c.buf, "sticky=0") != NULL, "empty sticky");

    CHECK(run_cli(&f, &c, arm, 2) == 0, "arm all rc 0");
    CHECK(strstr(c.buf, "filter=all") != NULL, "arm all text");
    for (i = 0; i < 10u; i++) {
        a2f_tap_pins_t p = pins((uint16_t)(0x1000u + i), (uint8_t)i, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(run_cli(&f, &c, s, 1) == 0, "status rc 0");
    CHECK(strstr(c.buf, "armed=1 count=10") != NULL, "status count");
    CHECK(strstr(c.buf, "captured=10") != NULL, "status captured");

    CHECK(run_cli(&f, &c, drain, 1) == 0, "drain rc 0");
    tap = a2f_mmio_tap(&f.mmio);
    n = a2f_tap_drain(tap, events, 64u);
    CHECK(n == 10, "model drain count");
    for (i = 0; i < (size_t)n; i++) {
        a2f_tap_record_t rec;
        char want[96];
        (void)a2f_tap_get(tap, i, &rec);
        snprintf(want, sizeof(want),
                 "rec %u cycle=%u addr=%04x data=%02x flags=%02x",
                 (unsigned)i, (unsigned)rec.cycle, (unsigned)rec.address,
                 (unsigned)rec.data, (unsigned)rec.flags);
        CHECK(strstr(c.buf, want) != NULL, "drain record line");
    }
    CHECK(strstr(c.buf, "drain: records=10") != NULL, "drain summary");
}

static void test_filters_and_reset(void)
{
    static a2f_tap_record_t ring[64];
    fake_t f;
    cap_t c;
    const char *arm_io[] = {"arm", "io"};
    const char *arm_slot[] = {"arm", "slot"};
    const char *arm_all[] = {"arm", "all"};
    const char *st[] = {"status"};
    const char *rst[] = {"reset"};
    size_t i;

    printf("-- filters / reset\n");
    fake_setup(&f, ring, 64u, 4u);
    CHECK(run_cli(&f, &c, arm_io, 2) == 0, "arm io");
    for (i = 0; i < 8u; i++) {
        uint16_t addr = (uint16_t)((i % 2u == 0u) ? 0xC000u : 0x2000u);
        a2f_tap_pins_t p = pins(addr, (uint8_t)i, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(run_cli(&f, &c, st, 1) == 0, "status io");
    CHECK(strstr(c.buf, "count=4") != NULL, "io-only captured 4");
    CHECK(strstr(c.buf, "filtered=4") != NULL, "io-only filtered 4");

    CHECK(run_cli(&f, &c, arm_slot, 2) == 0, "arm slot");
    for (i = 0; i < 8u; i++) {
        uint16_t addr = (uint16_t)((i % 2u == 0u) ? 0xC0C0u : 0xC400u);
        a2f_tap_pins_t p = pins(addr, (uint8_t)i, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(run_cli(&f, &c, st, 1) == 0, "status slot");
    CHECK(strstr(c.buf, "count=4") != NULL, "slot-only captured 4");

    CHECK(run_cli(&f, &c, arm_all, 2) == 0, "arm all again");
    CHECK(run_cli(&f, &c, rst, 1) == 0, "reset");
    CHECK(strstr(c.buf, "a2tapctl: reset") != NULL, "reset text");
    CHECK(run_cli(&f, &c, st, 1) == 0, "status after reset");
    CHECK(strstr(c.buf, "armed=0 count=0") != NULL, "reset cleared");
}

static void test_overflow(void)
{
    static a2f_tap_record_t ring[8];
    fake_t f;
    cap_t c;
    const char *st[] = {"status"};
    const char *arm[] = {"arm", "all"};
    const char *clr[] = {"clear-ovf"};
    const char *drain4[] = {"drain", "4"};
    size_t i;

    printf("-- overflow / clear-ovf\n");
    fake_setup(&f, ring, 8u, 4u);
    CHECK(run_cli(&f, &c, arm, 2) == 0, "arm");
    for (i = 0; i < 100u; i++) {
        a2f_tap_pins_t p = pins((uint16_t)(0x2000u + i), (uint8_t)i, 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    CHECK(run_cli(&f, &c, st, 1) == 0, "status");
    CHECK(strstr(c.buf, "count=8") != NULL, "full ring count");
    CHECK(strstr(c.buf, "overflow=92 sticky=1") != NULL, "overflow sticky");
    CHECK(run_cli(&f, &c, clr, 1) == 0, "clear-ovf rc 0");
    CHECK(strstr(c.buf, "sticky cleared") != NULL, "clear-ovf text");
    CHECK(run_cli(&f, &c, st, 1) == 0, "status 2");
    CHECK(strstr(c.buf, "overflow=92 sticky=0") != NULL,
          "counter kept, sticky cleared");
    CHECK(run_cli(&f, &c, drain4, 2) == 0, "drain 4 rc 0");
    CHECK(strstr(c.buf, "drain: records=4") != NULL, "drain 4 summary");
    CHECK(strstr(c.buf, "addr=205c") != NULL, "oldest survivor 0x205c");
}

static void test_slot_override(void)
{
    static a2f_tap_record_t ring[64];
    fake_t f;
    cap_t c;
    const char *a1[] = {"-s", "0", "status"};
    const char *a2[] = {"-s", "7", "status"};

    printf("-- slot override\n");
    fake_setup(&f, ring, 64u, 0u);
    CHECK(run_cli(&f, &c, a1, 3) == 0, "slot 0 status rc 0");
    CHECK(strstr(c.buf, "slot=0") != NULL, "slot 0 text");
    fake_setup(&f, ring, 64u, 7u);
    CHECK(run_cli(&f, &c, a2, 3) == 0, "slot 7 status rc 0");
    CHECK(strstr(c.buf, "slot=7") != NULL, "slot 7 text");
    fake_setup(&f, ring, 64u, 4u);
    CHECK(run_cli(&f, &c, a2, 3) == 4, "wrong window rc 4");
}

int main(void)
{
    printf("test_a2tapctl_host: A2-1872 HOST CLI tests\n");
    test_help_and_errors();
    test_no_card();
    test_status_arm_drain();
    test_filters_and_reset();
    test_overflow();
    test_slot_override();
    printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

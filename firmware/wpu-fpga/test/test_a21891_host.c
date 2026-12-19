/*
 * test_a21891_host.c — A2-1891/A2-1896 parity, HOST reference.
 *
 * Runs the committed a2tapctl CLI core against the C MMIO register
 * model for two held-out scenarios and asserts the drained/status text
 * is exactly the generated expectation:
 *   A (capacity 64): arm all -> feed 22 records -> drain (A2-1891);
 *   B (capacity 8):  the same 22 records overflow (14 evictions), then
 *                    status -> drain -> clear-ovf -> status plus four
 *                    bad commands (A2-1896).
 * The same scenarios are replayed by the 65C02 harness under a2emu65
 * and by the RTL testbench via a21891_vectors.txt /
 * a21891_overflow_vectors.txt.
 */
#include <stdio.h>
#include <string.h>

#include "a21891_trace.h"
#include "a21891_overflow_trace.h"
#include "a2fpga_tap_mmio.h"
#include "a2tapctl.h"

typedef struct {
    a2f_mmio_t mmio;
    uint16_t   base;
} fake_t;

static char   g_out[8192];
static size_t g_out_len;

static uint8_t fake_peek(void *ctx, uint16_t addr)
{
    fake_t *f = (fake_t *)ctx;
    if (addr < f->base || addr >= (uint16_t)(f->base + A2F_MMIO_WINDOW_SIZE)) {
        return 0u;
    }
    return a2f_mmio_read(&f->mmio, (uint8_t)(addr - f->base));
}

static void fake_poke(void *ctx, uint16_t addr, uint8_t val)
{
    fake_t *f = (fake_t *)ctx;
    if (addr < f->base || addr >= (uint16_t)(f->base + A2F_MMIO_WINDOW_SIZE)) {
        return;
    }
    a2f_mmio_write(&f->mmio, (uint8_t)(addr - f->base), val);
}

static void out_cb(void *ctx, const char *text)
{
    size_t n = strlen(text);
    (void)ctx;
    if (g_out_len + n + 2u < sizeof(g_out)) {
        memcpy(g_out + g_out_len, text, n);
        g_out_len += n;
        g_out[g_out_len++] = '\n';
        g_out[g_out_len] = '\0';
    }
}

static int run_cli(fake_t *f, const char *const *args, int nargs)
{
    a2f_guest_bus_t bus;
    const char *argv[8];
    int i;

    bus.ctx = f;
    bus.peek = fake_peek;
    bus.poke = fake_poke;
    argv[0] = "a2tapctl";
    for (i = 0; i < nargs; i++) {
        argv[i + 1] = args[i];
    }
    return a2tapctl_main(nargs + 1, (char **)argv, &bus, out_cb, NULL);
}

static void feed(a2f_mmio_t *mmio, const a21891_sample_t *samples, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        a2f_tap_pins_t p;
        memset(&p, 0, sizeof(p));
        p.addr = samples[i].addr;
        p.data = samples[i].data;
        p.rw_pin = (samples[i].flags & A2F_FLAG_WRITE) ? A2F_RW_PIN_WRITE
                                                       : A2F_RW_PIN_READ;
        p.ioselect = (uint8_t)((samples[i].flags & A2F_FLAG_IOSEL) ? 1 : 0);
        p.devsel = (uint8_t)((samples[i].flags & A2F_FLAG_DEVSEL) ? 1 : 0);
        p.irq = (uint8_t)((samples[i].flags & A2F_FLAG_IRQ) ? 1 : 0);
        p.res = (uint8_t)((samples[i].flags & A2F_FLAG_RESET) ? 1 : 0);
        (void)a2f_mmio_sample(mmio, &p, 0u);
    }
}

static void reset_out(void)
{
    g_out[0] = '\0';
    g_out_len = 0u;
}

int main(int argc, char **argv)
{
    static a2f_tap_record_t ring_a[A21891_CAPACITY];
    static a2f_tap_record_t ring_b[A21891_OVF_CAPACITY];
    fake_t fa;
    fake_t fb;
    const char *arm[] = {"arm", "all"};
    const char *status[] = {"status"};
    const char *drain[] = {"drain"};
    const char *clearovf[] = {"clear-ovf"};
    const char *bad1[] = {"frobnicate"};
    const char *bad2[] = {"-s", "9", "status"};
    const char *bad3[] = {"--bogus"};
    const char *bad4[] = {"status", "extra"};
    int failures = 0;
    int rc;

    /* Scenario A: positive path, ring never fills. */
    reset_out();
    memset(&fa, 0, sizeof(fa));
    (void)a2f_mmio_init(&fa.mmio, ring_a, A21891_CAPACITY);
    fa.base = 0xC0C0u;
    failures += (run_cli(&fa, arm, 2) != 0);
    feed(&fa.mmio, a21891_trace, A21891_COUNT);
    failures += (run_cli(&fa, drain, 1) != 0);
    if (strcmp(g_out, a21891_expected) != 0) {
        printf("FAIL: scenario A output != generated expectation\n");
        printf("---- got ----\n%s", g_out);
        printf("---- want ----\n%s", a21891_expected);
        failures++;
    }
    if (a2f_mmio_count(&fa.mmio) != A21891_COUNT) {
        failures++;
    }
    printf("A: records=%u bytes=%u crc32=%08x\n",
           (unsigned)a2f_mmio_count(&fa.mmio), (unsigned)g_out_len,
           (unsigned)a2f_crc32(0u, (const uint8_t *)g_out, g_out_len));
    if (argc > 1) {
        FILE *fp = fopen(argv[1], "wb");
        if (fp != NULL) {
            (void)fwrite(g_out, 1u, g_out_len, fp);
            fclose(fp);
        }
    }

    /* Scenario B: overflow (capacity 8) + clear-ovf + bad commands. */
    reset_out();
    memset(&fb, 0, sizeof(fb));
    (void)a2f_mmio_init(&fb.mmio, ring_b, A21891_OVF_CAPACITY);
    fb.base = 0xC0C0u;
    failures += (run_cli(&fb, arm, 2) != 0);
    feed(&fb.mmio, a21891_ovf_trace, A21891_OVF_COUNT);
    failures += (run_cli(&fb, status, 1) != 0);
    failures += (run_cli(&fb, drain, 1) != 0);
    failures += (run_cli(&fb, clearovf, 1) != 0);
    failures += (run_cli(&fb, status, 1) != 0);
    rc = run_cli(&fb, bad1, 1);
    failures += (rc != 2);
    rc = run_cli(&fb, bad2, 3);
    failures += (rc != 2);
    rc = run_cli(&fb, bad3, 1);
    failures += (rc != 2);
    rc = run_cli(&fb, bad4, 2);
    failures += (rc != 2);
    if (strcmp(g_out, a21891_ovf_expected) != 0) {
        printf("FAIL: scenario B output != generated expectation\n");
        printf("---- got ----\n%s", g_out);
        printf("---- want ----\n%s", a21891_ovf_expected);
        failures++;
    }
    if (a2f_mmio_count(&fb.mmio) != 8u) {
        printf("FAIL: scenario B count %u != 8\n",
               (unsigned)a2f_mmio_count(&fb.mmio));
        failures++;
    }
    if (a2f_mmio_overflow(&fb.mmio) != 14u) {
        printf("FAIL: scenario B overflow %u != 14\n",
               (unsigned)a2f_mmio_overflow(&fb.mmio));
        failures++;
    }
    printf("B: records=%u overflow=%u bytes=%u crc32=%08x\n",
           (unsigned)a2f_mmio_count(&fb.mmio),
           (unsigned)a2f_mmio_overflow(&fb.mmio), (unsigned)g_out_len,
           (unsigned)a2f_crc32(0u, (const uint8_t *)g_out, g_out_len));
    if (argc > 2) {
        FILE *fp = fopen(argv[2], "wb");
        if (fp != NULL) {
            (void)fwrite(g_out, 1u, g_out_len, fp);
            fclose(fp);
        }
    }
    printf("checks=%d failures=%d\n", 12, failures);
    return failures == 0 ? 0 : 1;
}

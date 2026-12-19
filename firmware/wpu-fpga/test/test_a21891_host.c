/*
 * test_a21891_host.c — A2-1891 positive-path parity, HOST reference.
 *
 * Runs the committed a2tapctl CLI core (arm all -> feed the held-out
 * trace -> drain) against the C MMIO register model and asserts the
 * drained output is exactly the generated expectation. The same trace
 * is replayed by the 65C02 harness under a2emu65 and by the RTL
 * testbench via a21891_vectors.txt.
 */
#include <stdio.h>
#include <string.h>

#include "a21891_trace.h"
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
    const char *argv[4];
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

int main(int argc, char **argv)
{
    static a2f_tap_record_t ring[A21891_CAPACITY];
    fake_t f;
    const char *arm[] = {"arm", "all"};
    const char *drain[] = {"drain"};
    size_t i;
    int failures = 0;

    printf("test_a21891_host: held-out trace (%d records, capacity %d)\n",
           A21891_COUNT, A21891_CAPACITY);
    memset(&f, 0, sizeof(f));
    (void)a2f_mmio_init(&f.mmio, ring, A21891_CAPACITY);
    f.base = 0xC0C0u;

    if (run_cli(&f, arm, 2) != 0) {
        printf("FAIL: arm all rc != 0\n");
        failures++;
    }
    for (i = 0; i < A21891_COUNT; i++) {
        a2f_tap_pins_t p;
        memset(&p, 0, sizeof(p));
        p.addr = a21891_trace[i].addr;
        p.data = a21891_trace[i].data;
        p.rw_pin = (a21891_trace[i].flags & A2F_FLAG_WRITE) ? A2F_RW_PIN_WRITE
                                                            : A2F_RW_PIN_READ;
        p.ioselect = (uint8_t)((a21891_trace[i].flags & A2F_FLAG_IOSEL) ? 1 : 0);
        p.devsel = (uint8_t)((a21891_trace[i].flags & A2F_FLAG_DEVSEL) ? 1 : 0);
        p.irq = (uint8_t)((a21891_trace[i].flags & A2F_FLAG_IRQ) ? 1 : 0);
        p.res = (uint8_t)((a21891_trace[i].flags & A2F_FLAG_RESET) ? 1 : 0);
        (void)a2f_mmio_sample(&f.mmio, &p, 0u);
    }
    if (run_cli(&f, drain, 1) != 0) {
        printf("FAIL: drain rc != 0\n");
        failures++;
    }
    if (g_out_len == 0) {
        printf("FAIL: empty CLI output\n");
        failures++;
    }
    if (strcmp(g_out, a21891_expected) != 0) {
        printf("FAIL: host CLI output != generated expectation\n");
        printf("---- got ----\n%s", g_out);
        printf("---- want ----\n%s", a21891_expected);
        failures++;
    }
    if (a2f_mmio_count(&f.mmio) != A21891_COUNT) {
        printf("FAIL: model count %u != %d\n",
               (unsigned)a2f_mmio_count(&f.mmio), A21891_COUNT);
        failures++;
    }
    if (argc > 1) {
        FILE *fp = fopen(argv[1], "wb");
        if (fp != NULL) {
            (void)fwrite(g_out, 1u, g_out_len, fp);
            fclose(fp);
        }
    }
    printf("host: records=%u bytes=%u crc32=%08x\n",
           (unsigned)a2f_mmio_count(&f.mmio), (unsigned)g_out_len,
           (unsigned)a2f_crc32(0u, (const uint8_t *)g_out, g_out_len));
    printf("checks=%d failures=%d\n", 4, failures);
    return failures == 0 ? 0 : 1;
}

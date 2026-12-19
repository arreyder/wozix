/*
 * a21891_guest_parity.c — A2-1891/A2-1896 parity, 65C02 harness.
 *
 * Compiled with mos-maux-clang and run under a2emu65. It exercises the
 * committed a2tapctl CLI core against the C MMIO register model in
 * guest memory for the same two held-out scenarios as the host test
 * (A: positive path; B: overflow + clear-ovf + bad commands), then
 * copies each CLI text output to a fixed dump block (2-byte length
 * header + NUL-terminated text) and spins:
 *   $4000 scenario A, $5000 scenario B.
 * The host extracts the dumps and compares them with the generated
 * expectations and the RTL testbench.
 *
 * No maux syscalls, no stdio: the CLI core writes through the out
 * callback and the harness never returns.
 */
#include <string.h>

#include "a21891_trace.h"
#include "a21891_overflow_trace.h"
#include "a2fpga_tap_mmio.h"
#include "a2tapctl.h"

#define A21891_DUMP_A 0x6000u
#define A21891_DUMP_B 0x7000u
#define A21891_OUT_MAX 4096u

static a2f_tap_record_t g_ring_a[A21891_CAPACITY];
static a2f_tap_record_t g_ring_b[A21891_OVF_CAPACITY];
static a2f_mmio_t      g_mmio;
static char            g_out[A21891_OUT_MAX];
static unsigned        g_out_len;

static uint8_t fake_peek(void *ctx, uint16_t addr)
{
    (void)ctx;
    if (addr < 0xC0C0u || addr >= 0xC0D0u) {
        return 0u;
    }
    return a2f_mmio_read(&g_mmio, (uint8_t)(addr - 0xC0C0u));
}

static void fake_poke(void *ctx, uint16_t addr, uint8_t val)
{
    (void)ctx;
    if (addr < 0xC0C0u || addr >= 0xC0D0u) {
        return;
    }
    a2f_mmio_write(&g_mmio, (uint8_t)(addr - 0xC0C0u), val);
}

static void out_cb(void *ctx, const char *text)
{
    size_t n = strlen(text);
    (void)ctx;
    if (g_out_len + n + 2u < A21891_OUT_MAX) {
        memcpy(g_out + g_out_len, text, n);
        g_out_len += (unsigned)n;
        g_out[g_out_len++] = '\n';
        g_out[g_out_len] = '\0';
    }
}

static int run_cli(const char *const *args, int nargs)
{
    a2f_guest_bus_t bus;
    const char *argv[8];
    int i;

    bus.ctx = NULL;
    bus.peek = fake_peek;
    bus.poke = fake_poke;
    argv[0] = "a2tapctl";
    for (i = 0; i < nargs; i++) {
        argv[i + 1] = args[i];
    }
    return a2tapctl_main(nargs + 1, (char **)argv, &bus, out_cb, NULL);
}

static void feed(const a21891_sample_t *samples, int count)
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
        (void)a2f_mmio_sample(&g_mmio, &p, 0u);
    }
}

static void dump(unsigned addr)
{
    volatile uint8_t *d = (volatile uint8_t *)addr;
    d[0] = (uint8_t)(g_out_len & 0xFFu);
    d[1] = (uint8_t)((g_out_len >> 8) & 0xFFu);
    memcpy((void *)(addr + 2u), g_out, g_out_len + 1u);
}

int main(void)
{
    const char *arm[] = {"arm", "all"};
    const char *status[] = {"status"};
    const char *drain[] = {"drain"};
    const char *clearovf[] = {"clear-ovf"};
    const char *bad1[] = {"frobnicate"};
    const char *bad2[] = {"-s", "9", "status"};
    const char *bad3[] = {"--bogus"};
    const char *bad4[] = {"status", "extra"};

    /* Scenario A: positive path. */
    g_out[0] = '\0';
    g_out_len = 0u;
    (void)a2f_mmio_init(&g_mmio, g_ring_a, A21891_CAPACITY);
    (void)run_cli(arm, 2);
    feed(a21891_trace, A21891_COUNT);
    (void)run_cli(drain, 1);
    dump(A21891_DUMP_A);

    /* Scenario B: overflow + clear-ovf + bad commands. */
    g_out[0] = '\0';
    g_out_len = 0u;
    (void)a2f_mmio_init(&g_mmio, g_ring_b, A21891_OVF_CAPACITY);
    (void)run_cli(arm, 2);
    feed(a21891_ovf_trace, A21891_OVF_COUNT);
    (void)run_cli(status, 1);
    (void)run_cli(drain, 1);
    (void)run_cli(clearovf, 1);
    (void)run_cli(status, 1);
    (void)run_cli(bad1, 1);
    (void)run_cli(bad2, 3);
    (void)run_cli(bad3, 1);
    (void)run_cli(bad4, 2);
    dump(A21891_DUMP_B);

    for (;;) {
    }
    return 0;
}

/*
 * a21891_guest_parity.c — A2-1891 positive-path parity, 65C02 harness.
 *
 * Compiled with mos-maux-clang and run under a2emu65. It exercises the
 * committed a2tapctl CLI core (arm all -> feed the held-out trace ->
 * drain) against the C MMIO register model in guest memory, then copies
 * the CLI's text output to $4000 (2-byte length header + NUL-terminated
 * text) and spins. The host extracts the dump and compares it with the
 * generated expectation and the RTL testbench.
 *
 * No maux syscalls, no stdio: the CLI core writes through the out
 * callback and the harness never returns.
 */
#include <string.h>

#include "a21891_trace.h"
#include "a2fpga_tap_mmio.h"
#include "a2tapctl.h"

#define A21891_DUMP_ADDR 0x4000u
#define A21891_OUT_MAX   2048u

static a2f_tap_record_t g_ring[A21891_CAPACITY];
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
    const char *argv[4];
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

int main(void)
{
    const char *arm[] = {"arm", "all"};
    const char *drain[] = {"drain"};
    volatile uint8_t *dump = (volatile uint8_t *)A21891_DUMP_ADDR;
    unsigned i;

    (void)a2f_mmio_init(&g_mmio, g_ring, A21891_CAPACITY);
    (void)run_cli(arm, 2);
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
        (void)a2f_mmio_sample(&g_mmio, &p, 0u);
    }
    (void)run_cli(drain, 1);

    dump[0] = (uint8_t)(g_out_len & 0xFFu);
    dump[1] = (uint8_t)((g_out_len >> 8) & 0xFFu);
    memcpy((void *)(A21891_DUMP_ADDR + 2u), g_out, g_out_len + 1u);
    for (;;) {
    }
    return 0;
}

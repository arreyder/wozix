/* main_cogs_open.c - clean-slate open CoGS (A2-1900) RP2350 entry point.
 *
 * Boot order (docs/architecture/cogs-open-wpu-target.md section 3):
 *   1. wpu_bus_safe_start() runs before anything can appear on the //e bus.
 *      The shipped descriptor carries the placeholder pin map, so the
 *      sequence touches no pad and never asserts the bus timing lock: the
 *      target stays silent high-Z until the metered continuity record
 *      replaces the map in src/wpu_board_cogs_open.c.
 *   2. Only the USB CDC (host-facing, not //e-visible) and the WPU bridge
 *      come up; the slot bus decoder remains bench bring-up work.
 *   3. The W5500 seam is linked but never probed here: no SPI pin is known
 *      before the continuity record, and networking must not be able to
 *      disturb compute (spec section 4).  w5500_net_enable() is the
 *      single, owner-gated bring-up call for a future probed map.
 *
 * A failed bus-safe boot (bad descriptor / pad failure / lock failure)
 * halts the target with every pin already returned to high-Z by the abort
 * path; nothing on the //e side ever sees a half-decoded card.
 */
#include <stdint.h>

#include "pico/stdlib.h"

#include "wpu_bsp.h"
#include "wpu_gpio_safe.h"
#include "wpu_mod.h"
#include "wpu_rp2350_bridge.h"
#include "wpu_usb_cdc.h"
#include "w5500_spi_iface.h"

static wpu_usb_cdc_t g_usb;
static wpu_bridge_t g_bridge;
static uint8_t g_arena[WPU_MEM_MAX];
static wpu_bus_safe_t g_safe;
static w5500_net_t g_net;

/* --- RP2350 pad operations for the bus-safe sequence ------------------- */
/* All of these keep the pad a floating input until an explicit drive after
 * the bus timing lock; the sequence itself never calls sdk_pin_drive(). */
static int sdk_pin_high_z(void *ctx, uint8_t gpio)
{
    (void)ctx;
    if (gpio >= WPU_GPIO_MAX)
        return -1;
    gpio_init(gpio);               /* input, pulls disabled */
    gpio_set_dir(gpio, GPIO_IN);
    gpio_disable_pulls(gpio);
    gpio_put(gpio, 0);             /* output latch low while an input */
    return 0;
}

static int sdk_pin_drive(void *ctx, uint8_t gpio, int level)
{
    (void)ctx;
    if (gpio >= WPU_GPIO_MAX)
        return -1;
    gpio_init(gpio);
    gpio_put(gpio, level != 0);
    gpio_set_dir(gpio, GPIO_OUT);
    return 0;
}

static int sdk_bus_timing_lock(void *ctx)
{
    (void)ctx;
    /* The PIO/decode timing program is the owner-gated bench bring-up step
     * that only exists after the continuity record; reaching this point
     * with the shipped placeholder map is impossible (UNPROBED path). */
    return 0;
}

static const wpu_gpio_ops_t g_sdk_gpio_ops = {
    sdk_pin_high_z,
    sdk_pin_drive,
    sdk_bus_timing_lock
};

static void halt(void)
{
    for (;;)
        tight_loop_contents();
}

int main(void)
{
    const wpu_board_t *board = wpu_board_cogs_open();
    wpu_bus_safe_result_t boot;

    stdio_init_all();

    boot = wpu_bus_safe_start(&g_safe, board, &g_sdk_gpio_ops, NULL);
    if (boot != WPU_BUS_SAFE_LOCKED && boot != WPU_BUS_SAFE_UNPROBED) {
        /* Failed boot: every touched pad is high-Z again (abort ran inside
         * the sequence) and the //e bus stays untouched.  Keep the USB
         * console alive for diagnostics; never proceed to decode. */
        halt();
    }

    if (wpu_usb_cdc_init(&g_usb, board) != 0)
        halt();
    wpu_bridge_init(&g_bridge, g_arena, sizeof(g_arena), 0u);
    if (wpu_bridge_attach(&g_bridge, wpu_usb_cdc_proto(&g_usb)) != 0)
        halt();

    w5500_net_init(&g_net); /* linked, disabled until a probed SPI map exists */

    for (;;) {
        uint8_t in[64];
        int n = stdio_get_until((char *)in, (int)sizeof(in),
                                make_timeout_time_us(1000));
        uint16_t off = 0u;

        while (n > 0 && off < (uint16_t)n) {
            uint16_t got = wpu_usb_cdc_rx(&g_usb, in + off,
                                          (uint16_t)(n - off));

            if (got == 0u) {
                uint8_t out[64];
                uint16_t m = wpu_usb_cdc_poll(&g_usb, out, sizeof(out));

                if (m)
                    stdio_put_string((const char *)out, m, false, false);
                else
                    break;
                continue;
            }
            off = (uint16_t)(off + got);
        }

        for (;;) {
            uint8_t out[64];
            uint16_t got = wpu_usb_cdc_poll(&g_usb, out, sizeof(out));

            if (got == 0u)
                break;
            stdio_put_string((const char *)out, got, false, false);
        }
        stdio_flush();
    }
}

/* main_cdc.c — standalone Pico 2 WH USB CDC firmware entry point.
 *
 * A2-1875 introduced this entry (TinyUSB CDC -> wpu_usb_cdc framed transport
 * with the wpu_mod_v1 bridge attached); A2-1876 built the first real .uf2
 * with a pico_stdio_usb pump in main.c.  A2-1877 reconciles both into this
 * single target:
 *   - USB enumeration, descriptors and the TinyUSB task come from the SDK's
 *     pico_stdio_usb (no private tusb_config.h / descriptor callbacks; a
 *     private config would shadow the SDK's and break enumeration);
 *   - bytes move in bulk and binary-clean: stdio_get_until() for CDC RX,
 *     stdio_put_string(..., newline=false, cr_translation=false) for TX.
 *   CDC RX -> wpu_usb_cdc_rx()      (host bytes into the proto parser)
 *   wpu_usb_cdc_poll() -> CDC TX    (framed responses back to the host)
 *
 * Built only with the Pico SDK (`make -C firmware/wpu-rp2350 pico`);
 * without PICO_SDK_PATH the target keeps the explicit WPU-PICO-SKIP verdict.
 * The Apple II slot bus decoder is still bench bring-up work.  Nothing is
 * flashed by automation (owner-gated; see README.md).
 */
#include <stdint.h>
#include "pico/stdlib.h"

#include "wpu_bsp.h"
#include "wpu_mod.h"
#include "wpu_rp2350_bridge.h"
#include "wpu_usb_cdc.h"

static wpu_usb_cdc_t g_usb;
static wpu_bridge_t g_bridge;
static uint8_t g_arena[WPU_MEM_MAX];

static void halt(void)
{
    for (;;)
        tight_loop_contents();
}

int main(void)
{
    stdio_init_all();

    if (wpu_usb_cdc_init(&g_usb, wpu_board_a2pico2()) != 0)
        halt();
    wpu_bridge_init(&g_bridge, g_arena, sizeof(g_arena), 0u);
    if (wpu_bridge_attach(&g_bridge, wpu_usb_cdc_proto(&g_usb)) != 0)
        halt();

    for (;;) {
        uint8_t in[64];
        int n = stdio_get_until((char *)in, (int)sizeof(in),
                                make_timeout_time_us(1000));
        uint16_t off = 0u;

        while (n > 0 && off < (uint16_t)n) {
            uint16_t got = wpu_usb_cdc_rx(&g_usb, in + off,
                                          (uint16_t)(n - off));
            if (got == 0u) {
                /* RX ring full: drain responses, then retry the rest. */
                uint8_t out[64];
                uint16_t m = wpu_usb_cdc_poll(&g_usb, out, sizeof(out));
                if (m)
                    stdio_put_string((const char *)out, m, false, false);
                else
                    break; /* counted in rx_overflows */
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

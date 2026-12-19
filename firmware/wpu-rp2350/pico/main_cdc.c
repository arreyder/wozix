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
 *
 * A2-1912: the A2-1882/A2-1888 GH20 predictor entry (fold entry `main.c`)
 * is folded in here under -DWPU_GH20_PREDICT=1: the consolidated target
 * keeps this A2-1877 transport and the predictor boot self-test lives in
 * `wpu_gh20_boot_selftest()` below.
 */
#include <stdint.h>
#include "pico/stdlib.h"

#include "wpu_bsp.h"
#include "wpu_mod.h"
#include "wpu_rp2350_bridge.h"
#include "wpu_usb_cdc.h"
#include "wpu_firmware.h"

static wpu_usb_cdc_t g_usb;
static wpu_bridge_t g_bridge;
static uint8_t g_arena[WPU_MEM_MAX];

static void halt(void)
{
    for (;;)
        tight_loop_contents();
}

#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
/* A2-1882/A2-1888 (folded from the A2-1876 entry): the slot path is
 * compiled into the image so the GH20 predictor runs where the 65C02 slot
 * decode will call it.  Boot self-test: one crc32 descriptor submit
 * (role $C020, hash $1234, 64 bytes) and its matching 7-byte readback,
 * i.e. the A2-1876 capture protocol in miniature. */
static void wpu_gh20_boot_selftest(void)
{
    static const uint8_t desc[7] = {1u, 0x20u, 0xC0u, 0x34u, 0x12u,
                                    0x40u, 0x00u};
    unsigned k;

    wpu_firmware_init();
    for (k = 0u; k < 7u; k++)
        wpu_bus_write(k, desc[k], 0u);
    for (k = 0u; k < 7u; k++)
        (void)wpu_bus_read(8u + k, 0u);
}
#endif

int main(void)
{
    stdio_init_all();

    if (wpu_usb_cdc_init(&g_usb, wpu_board_a2pico2()) != 0)
        halt();
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
    wpu_gh20_boot_selftest();
#endif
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

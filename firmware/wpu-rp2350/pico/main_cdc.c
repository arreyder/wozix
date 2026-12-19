/* main_cdc.c — A2-1875: standalone Pico 2 WH USB CDC firmware entry point.
 *
 * Wires TinyUSB's device CDC stream straight into the framed transport:
 *   CDC RX -> wpu_usb_cdc_rx()      (host bytes into the proto parser)
 *   wpu_usb_cdc_poll() -> CDC TX    (framed responses back to the host)
 * The wpu_mod_v1 runtime is attached to the same proto, so a spare Pico 2
 * WH on /dev/ttyACM* speaks the exact WSP protocol and module lifecycle as
 * the A2Pico2 card slot, with zero Apple //e dependency.
 *
 * Built only with the Pico SDK (`make -C firmware/wpu-rp2350 pico`);
 * without PICO_SDK_PATH the target keeps the explicit WPU-PICO-SKIP
 * verdict and nothing here is compiled.  Nothing is flashed by automation.
 */
#include "pico/stdlib.h"
#include "tusb.h"

#include "wpu_rp2350_bridge.h"
#include "wpu_usb_cdc.h"

#ifndef BOARD_TUD_RHPORT
#define BOARD_TUD_RHPORT 0
#endif

static wpu_usb_cdc_t g_usb;
static wpu_bridge_t g_bridge;
static uint8_t g_arena[WPU_MEM_MAX];

int main(void)
{
    board_init();
    stdio_init_all();
    tud_init(BOARD_TUD_RHPORT);

    if (wpu_usb_cdc_init(&g_usb, wpu_board_a2pico2()) != 0)
        return 1;
    wpu_bridge_init(&g_bridge, g_arena, sizeof(g_arena), 0u);
    if (wpu_bridge_attach(&g_bridge, wpu_usb_cdc_proto(&g_usb)) != 0)
        return 1;

    for (;;) {
        tud_task();

        if (tud_cdc_available()) {
            uint8_t in[64];
            uint32_t n = tud_cdc_read(in, sizeof(in));
            uint16_t off = 0u;

            while (off < (uint16_t)n) {
                uint16_t got = wpu_usb_cdc_rx(&g_usb, in + off,
                                              (uint16_t)(n - off));
                if (got == 0u)
                    break; /* RX ring full; the drain below frees room */
                off = (uint16_t)(off + got);
            }
        }

        for (;;) {
            uint8_t out[64];
            uint16_t got = wpu_usb_cdc_poll(&g_usb, out, sizeof(out));

            if (got == 0u)
                break;
            tud_cdc_write(out, got);
        }
        tud_cdc_write_flush();
    }
}

/* A2-1876 (GH #16/#17): standalone Pico 2 WH firmware entry point.
 *
 * Pumps the A2-1870 USB CDC framed transport: host bytes arrive over the
 * Pico SDK stdio (USB CDC when WPU_PICO_USB_STDIO=ON, else UART), feed the
 * wpu_proto state machine with the wpu_rp2350_bridge attached, and response
 * bytes go back raw (putchar_raw: no CRLF translation, binary safe).
 * The Apple II slot bus decoder is still bench bring-up work and is not
 * wired here.  Physical flashing is owner-gated (README.md).
 */
#include <stdint.h>
#include "pico/stdlib.h"

#include "wpu_bsp.h"
#include "wpu_usb_cdc.h"
#include "wpu_rp2350_bridge.h"
#include "wpu_mod.h"

#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
/* A2-1882: the slot path is compiled into the image so the GH20
 * predictor runs where the 65C02 slot decode will call it; keep the
 * entry points reachable until the bus decoder is wired. */
void wpu_firmware_init(void);
extern uint8_t wpu_bus_read(unsigned offset);
extern void wpu_bus_write(unsigned offset, uint8_t val);
#endif

static wpu_usb_cdc_t usb;
static wpu_bridge_t bridge;
static uint8_t arena[WPU_MEM_MAX];
static uint8_t outbuf[256];

int main(void)
{
    stdio_init_all();
    if (wpu_usb_cdc_init(&usb, wpu_board_a2pico2()) != 0)
        for (;;) tight_loop_contents();
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
    wpu_firmware_init();
    wpu_bus_write(2u, 0x04u);      /* CRC32-INIT: a real slot submit */
    (void)wpu_bus_read(0xCu);      /* R0 readback: the matching demand */
#endif
    wpu_bridge_init(&bridge, arena, sizeof(arena), 0u);
    if (wpu_bridge_attach(&bridge, wpu_usb_cdc_proto(&usb)) != 0)
        for (;;) tight_loop_contents();

    for (;;) {
        int c;
        while ((c = getchar_timeout_us(0)) >= 0) {
            uint8_t b = (uint8_t)c;
            if (wpu_usb_cdc_rx(&usb, &b, 1u) == 0u)
                break; /* RX full: drain TX first, counted in rx_overflows */
        }
        uint16_t n;
        while ((n = wpu_usb_cdc_poll(&usb, outbuf, sizeof(outbuf))) != 0u) {
            for (uint16_t i = 0; i < n; i++)
                putchar_raw(outbuf[i]);
        }
        stdio_flush();
    }
}

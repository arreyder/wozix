/* wpu_usb_cdc.c — USB CDC framed byte-stream adapter (A2-1870, GH16/#17).
 *
 * See include/wpu_usb_cdc.h for the contract.  The adapter is deliberately
 * policy-free about the USB stack: the CDC RX callback calls
 * `wpu_usb_cdc_rx()` with whatever chunk the endpoint delivered, and the
 * main loop calls `wpu_usb_cdc_poll()` and writes the bytes to the CDC IN
 * endpoint (e.g. `tud_cdc_write()`), so the same object is host-testable.
 */
#include "wpu_usb_cdc.h"

#include <string.h>

int wpu_usb_cdc_init(wpu_usb_cdc_t *u, const wpu_board_t *board)
{
    if (u == NULL || board == NULL)
        return -1;
    memset(u, 0, sizeof(*u));
    if (wpu_ring_init(&u->rx, u->rx_storage, sizeof(u->rx_storage)) != 0)
        return -1;
    if (wpu_ring_init(&u->tx, u->tx_storage, sizeof(u->tx_storage)) != 0)
        return -1;
    wpu_proto_init(&u->proto, board);
    return 0;
}

wpu_proto_t *wpu_usb_cdc_proto(wpu_usb_cdc_t *u)
{
    return (u == NULL) ? NULL : &u->proto;
}

uint16_t wpu_usb_cdc_rx(wpu_usb_cdc_t *u, const uint8_t *data, uint16_t len)
{
    uint16_t space, n, wrote;

    if (u == NULL || data == NULL || len == 0u)
        return 0u;
    space = wpu_ring_space(&u->rx);
    n = (len < space) ? len : space;
    wrote = wpu_ring_write(&u->rx, data, n);
    u->stats.bytes_in += wrote;
    if (wrote < len)
        u->stats.rx_overflows += (uint32_t)(len - wrote);
    return wrote;
}

uint16_t wpu_usb_cdc_poll(wpu_usb_cdc_t *u, uint8_t *out, uint16_t cap)
{
    uint16_t got = 0u;

    if (u == NULL || out == NULL || cap == 0u)
        return 0u;

    /* Feed host bytes while a full response frame can still be emitted.
     * One feed byte emits at most WPU_FRAME_MAX bytes into TX, so keeping
     * the margin free means no response is ever truncated; the host drains
     * and calls again. */
    while (wpu_ring_count(&u->rx) > 0u) {
        uint8_t b;

        if (wpu_ring_space(&u->tx) < WPU_USB_CDC_TX_MARGIN) {
            u->stats.tx_backpressure++;
            break;
        }
        if (wpu_ring_read(&u->rx, &b, 1u) != 1u)
            break;
        wpu_proto_feed(&u->proto, b, &u->tx);
    }

    /* Hand the device's pending bytes to the caller. */
    got = wpu_ring_read(&u->tx, out, cap);
    u->stats.bytes_out += got;
    return got;
}

/* wpu_usb_cdc.h — USB CDC framed byte-stream adapter (A2-1870, GH16/#17).
 *
 * Bridges an arbitrary-chunked USB CDC byte stream to the framed WPU
 * protocol: host bytes go into the RX ring, `wpu_usb_cdc_poll()` feeds them
 * through `wpu_proto_feed()` (frame resync, CRC, partial-frame persistence)
 * into the TX ring, and copies the device's response bytes back out for the
 * CDC IN endpoint.  The caller attaches a `wpu_rp2350_bridge` (or any proto
 * hook) to `wpu_usb_cdc_proto()` exactly as on the slot bus, so a standalone
 * Pico 2 WH over /dev/ttyACM* speaks the same wire protocol with zero Apple
 * //e slot dependency.
 *
 * Backpressure contract: the adapter never truncates a response frame.  It
 * stops feeding input while the TX ring lacks room for a full frame plus
 * margin (`tx_backpressure`), and the host drains the pending bytes first.
 * Host bytes are dropped only when the RX ring is genuinely full
 * (`rx_overflows`); partial frames simply wait in the proto state machine.
 *
 * Zero dynamic allocation; all storage lives in the caller-owned adapter.
 */
#ifndef WPU_USB_CDC_H
#define WPU_USB_CDC_H

#include <stddef.h>
#include <stdint.h>

#include "wpu_bsp.h"

/* Ring capacities (power of two, >= 2 * WPU_FRAME_MAX). */
#define WPU_USB_CDC_RX_CAP 1024u
#define WPU_USB_CDC_TX_CAP 1024u

/* A single feed byte can emit at most one full frame (266 B); keep this much
 * more free before feeding so backpressure stops before any frame is cut. */
#define WPU_USB_CDC_TX_MARGIN (WPU_FRAME_MAX + 32u)

/* Ticks/polls may bound their pump work with this budget. */
#define WPU_USB_CDC_POLL_BUDGET 4096u

typedef struct {
    uint32_t bytes_in;        /* CDC bytes accepted from the host        */
    uint32_t bytes_out;       /* CDC bytes handed back to the host       */
    uint32_t rx_overflows;    /* host bytes dropped: RX ring full        */
    uint32_t tx_backpressure; /* polls that stopped feeding TX-full early */
} wpu_usb_cdc_stats_t;

typedef struct {
    wpu_proto_t proto; /* frame state machine + attached hook */
    wpu_ring_t rx;     /* host -> device bytes */
    wpu_ring_t tx;     /* device -> host bytes */
    uint8_t rx_storage[WPU_USB_CDC_RX_CAP];
    uint8_t tx_storage[WPU_USB_CDC_TX_CAP];
    wpu_usb_cdc_stats_t stats;
} wpu_usb_cdc_t;

/* Initialise the adapter on `board`.  Returns 0, or -1 on a bad argument or
 * ring-size failure.  Wipes stats and both rings. */
int wpu_usb_cdc_init(wpu_usb_cdc_t *u, const wpu_board_t *board);

/* The proto instance to attach a bridge/hook to (may be NULL-checked by the
 * caller).  Valid until the next init. */
wpu_proto_t *wpu_usb_cdc_proto(wpu_usb_cdc_t *u);

/* Accept up to `len` host bytes.  Returns the number accepted; any shortfall
 * is counted in `rx_overflows` (the caller may retry after a poll). */
uint16_t wpu_usb_cdc_rx(wpu_usb_cdc_t *u, const uint8_t *data, uint16_t len);

/* Pump pending host bytes through the proto state machine while the TX ring
 * has frame headroom, then copy up to `cap` response bytes to `out`.
 * Returns the number of bytes written to `out` (0 when idle).  Call until it
 * returns 0 and the RX ring is empty to flush a burst. */
uint16_t wpu_usb_cdc_poll(wpu_usb_cdc_t *u, uint8_t *out, uint16_t cap);

#endif /* WPU_USB_CDC_H */

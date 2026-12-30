/* wpu_gfx_hal.h -- board-agnostic transport/capability HAL for the
 * portable RP2350 graphics coprocessor (A2-4243, gh#118/#99).
 *
 * The rendering core (wpu_gfx_core.h) knows nothing about pins,
 * electricals, slot wiring or bus timing.  A board layer binds one
 * wpu_gfx_hal_t per carrier:
 *   - A2Pico2 Slot-1 reference: register mailbox + burst FIFO plane
 *     (firmware/wpu-rp2350/include/wpu_a2pico2_slot1_fast.h).
 *   - Open CoGS Slot-6: shared A/D bus PIO plane; its wiring and
 *     electricals are NOT assumed identical to A2Pico2 (see
 *     docs/research/open-cogs-phase0-audit.md).  IRQ polarity differs
 *     (CoGS GPIO18 is active-high at the GPIO; the WPU BSP convention
 *     is active-low), so IRQ is an explicit capability, never assumed.
 *   - Open CoGS network framebuffer sink (gh#119): remote FB over the
 *     W5500 Ethernet path; dirty spans are delivered as packets.
 * Zero board-pin or electrical assumptions live in this header.
 */
#ifndef WPU_GFX_HAL_H
#define WPU_GFX_HAL_H
#include <stddef.h>
#include <stdint.h>

#define WPU_GFX_HAL_CAP_ASYNC_SUBMIT   0x01u /* submit returns before completion */
#define WPU_GFX_HAL_CAP_POLL           0x02u /* poll() reports completion state */
#define WPU_GFX_HAL_CAP_EVENT          0x04u /* completion can raise an event/IRQ */
#define WPU_GFX_HAL_CAP_IRQ            0x08u /* board asserts an IRQ line on completion */
#define WPU_GFX_HAL_CAP_REMOTE_FB      0x10u /* sink is a remote/network framebuffer */
#define WPU_GFX_HAL_CAP_BURST_FIFO     0x20u /* byte-stream burst sink (FIFO page) */
#define WPU_GFX_HAL_CAP_SYNC_ONLY      0x40u /* submit blocks until done */

typedef enum {
    WPU_GFX_BOARD_NONE = 0,
    WPU_GFX_BOARD_A2PICO2_SLOT1 = 1,
    WPU_GFX_BOARD_OPEN_COGS_SLOT6 = 2,
    WPU_GFX_BOARD_OPEN_COGS_NETFB = 3, /* gh#119 remote sink */
    WPU_GFX_BOARD_HOST_NULL = 4        /* host tests / loopback capture */
} wpu_gfx_board_t;

typedef enum {
    WPU_GFX_SUBMIT_OK = 0,
    WPU_GFX_SUBMIT_BUSY = 1,     /* async sink still draining (backpressure) */
    WPU_GFX_SUBMIT_ERR = 2,      /* transport error / bad args */
    WPU_GFX_SUBMIT_WOULD_BLOCK = 3
} wpu_gfx_submit_status_t;

typedef enum {
    WPU_GFX_POLL_PENDING = 0,
    WPU_GFX_POLL_DONE = 1,
    WPU_GFX_POLL_ERR = 2
} wpu_gfx_poll_status_t;

typedef struct wpu_gfx_hal wpu_gfx_hal_t;
struct wpu_gfx_hal {
    wpu_gfx_board_t board;
    uint32_t caps;              /* WPU_GFX_HAL_CAP_* mask */
    uint32_t max_burst_bytes;   /* 0 = unbounded by HAL (core still chunks) */
    uint32_t bytes_per_us_x1000;/* modeled/measured throughput for FPS ceilings;
                                   0 = unknown (core reports transfer as unbounded) */
    void *ctx;                  /* board-private state */
    /* Queue one dirty-span batch for transport.  Must copy or retain
     * per caps; async sinks return BUSY instead of overwriting. */
    wpu_gfx_submit_status_t (*submit)(wpu_gfx_hal_t *hal, const uint8_t *spans,
                                      size_t len, uint32_t seq);
    /* Completion query.  Required iff CAP_POLL; sync sinks may return
     * DONE unconditionally. */
    wpu_gfx_poll_status_t (*poll)(wpu_gfx_hal_t *hal, uint32_t seq);
    /* Best-effort cancel of an in-flight batch (seq 0 = current). */
    void (*cancel)(wpu_gfx_hal_t *hal, uint32_t seq);
};

/* Reference capability profiles (documentation values, not wiring):
 * A2Pico2 Slot-1: async submit + poll + burst FIFO, optional IRQ.
 * Open CoGS Slot-6: async submit + poll, burst size board-defined.
 * Open CoGS net-FB: remote sink, packet burst, poll/event, no slot IRQ. */
static const struct { wpu_gfx_board_t board; uint32_t caps; } wpu_gfx_hal_profiles[3] = {
    { WPU_GFX_BOARD_A2PICO2_SLOT1, WPU_GFX_HAL_CAP_ASYNC_SUBMIT | WPU_GFX_HAL_CAP_POLL |
      WPU_GFX_HAL_CAP_EVENT | WPU_GFX_HAL_CAP_IRQ | WPU_GFX_HAL_CAP_BURST_FIFO },
    { WPU_GFX_BOARD_OPEN_COGS_SLOT6, WPU_GFX_HAL_CAP_ASYNC_SUBMIT | WPU_GFX_HAL_CAP_POLL |
      WPU_GFX_HAL_CAP_BURST_FIFO },
    { WPU_GFX_BOARD_OPEN_COGS_NETFB, WPU_GFX_HAL_CAP_ASYNC_SUBMIT | WPU_GFX_HAL_CAP_POLL |
      WPU_GFX_HAL_CAP_EVENT | WPU_GFX_HAL_CAP_REMOTE_FB },
};

#endif /* WPU_GFX_HAL_H */

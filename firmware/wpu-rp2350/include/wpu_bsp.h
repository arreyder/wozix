/* wpu_bsp.h — board targets and the portable WPU core (clean-room).
 *
 * Everything in this library is host-testable C11 with no dynamic
 * allocation: the ring and the protocol state machine run unchanged on the
 * RP2350 and on the test host.
 */
#ifndef WPU_BSP_H
#define WPU_BSP_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include "wpu_abi.h"

/* --- Board targets ----------------------------------------------------- */
#define WPU_BOARD_A2PICO2      0x0001u /* A2Pico2 reference peripheral, slot 5 */
#define WPU_BOARD_COGS_CARRIER 0x0002u /* CoGS carrier, slot 6, owner-gated    */
#define WPU_BOARD_COGS_OPEN    0x0003u /* clean-slate open CoGS (A2-1900)      */
#define WPU_BOARD_A2PICO2_SLOT1 0x0004u /* standard A2Pico2 spare, slot 1 (A2-3598) */

#define WPU_SLOT_A2PICO2 5u
#define WPU_SLOT_A2PICO2_SPARE 1u
#define WPU_SLOT_COGS    6u

/* Logical slot-bus signals. Index-stable: the GPIO numbers live in the
 * per-board pin map, not in this enum. */
enum wpu_signal {
    WPU_SIG_PHI0 = 0,
    WPU_SIG_RW,
    WPU_SIG_RES,
    WPU_SIG_IRQ,
    WPU_SIG_DEVSEL,
    WPU_SIG_IOSEL,
    WPU_SIG_IOSTROBE,
    WPU_SIG_D0,
    WPU_SIG_D1,
    WPU_SIG_D2,
    WPU_SIG_D3,
    WPU_SIG_D4,
    WPU_SIG_D5,
    WPU_SIG_D6,
    WPU_SIG_D7,
    WPU_SIG_COUNT
};

/* A map is a *placeholder* while UNPROBED is set: every gpio entry must be
 * treated as unknown and must not be touched (A2-1900).  A map may only be
 * used to drive the bus when UNPROBED is clear AND CONTINUITY_VERIFIED is
 * set -- the latter is the compiled-in marker of the metered per-net
 * continuity record the clean-slate open CoGS target requires. */
#define WPU_PINMAP_FLAG_UNPROBED              0x01u /* no bench-verified GPIO map yet */
#define WPU_PINMAP_FLAG_CONTINUITY_VERIFIED   0x02u /* continuity record compiled in  */
#define WPU_GPIO_MAX             48u   /* RP2350B package upper GPIO bound  */

typedef struct {
    uint8_t gpio[WPU_SIG_COUNT]; /* RP2350 GPIO index per logical signal */
    uint8_t flags;               /* WPU_PINMAP_FLAG_*                  */
} wpu_pinmap_t;

/* Recovery paths.  A board may always be restored by the owner; the flags
 * say *how*, and whether a destructive operation needs an explicit owner
 * action first. */
#define WPU_REC_UF2        (1u << 0) /* UF2 drag/drop via the RP2350 BootROM */
#define WPU_REC_BOOTSEL    (1u << 1) /* BOOTSEL strap reachable              */
#define WPU_REC_OWNER_ONLY (1u << 2) /* never automated / never implicit     */

typedef struct {
    uint16_t board_id;
    const char *name;
    uint8_t slot;          /* Apple II slot 1..7                      */
    uint32_t caps;         /* WPU_CAP_*                               */
    uint16_t max_frame;    /* <= WPU_FRAME_MAX                        */
    uint16_t tx_ring;      /* bytes; power of two, >= max_frame       */
    uint16_t rx_ring;      /* bytes; power of two, >= max_frame       */
    uint32_t recovery;     /* WPU_REC_*                               */
    uint8_t coGS_guard;    /* 1 = never overwrite resident firmware    */
    uint32_t clock_khz;    /* nominal PIO/system clock                 */
    const wpu_pinmap_t *pins;
} wpu_board_t;

const wpu_board_t *wpu_board_a2pico2(void);
const wpu_board_t *wpu_board_cogs(void);
const wpu_board_t *wpu_board_cogs_open(void);
const wpu_board_t *wpu_board_a2pico2_slot1(void);
const wpu_board_t *wpu_board_find(uint16_t board_id);
const char *wpu_board_name(uint16_t board_id);

/* Validate a descriptor (shipped or synthetic).  Returns 0 when valid,
 * -1 otherwise; `err` (may be NULL) receives a short diagnostic. */
int wpu_board_validate(const wpu_board_t *b, char *err, size_t errlen);

/* Encode the CAPS response payload; returns WPU_CAPS_PAYLOAD_LEN. */
uint16_t wpu_caps_encode(const wpu_board_t *b, uint8_t out[WPU_CAPS_PAYLOAD_LEN],
                         uint8_t *flags_out);

/* --- CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection) ------ */
uint16_t wpu_crc16(const uint8_t *p, size_t n);
uint16_t wpu_crc16_update(uint16_t crc, const uint8_t *p, size_t n);

/* --- Bounded lock-free SPSC byte ring ---------------------------------- *
 *
 * One producer and one consumer, each on its own context.  `head` is
 * written by the producer, `tail` by the consumer; both are C11 atomics so
 * the same code is race-free on the host and on the RP2350.  Capacity must
 * be a power of two >= WPU_RING_MIN_CAP.
 */
#define WPU_RING_MIN_CAP 64u

typedef struct {
    uint8_t *storage;
    uint16_t mask;         /* capacity - 1 when valid, 0 when not      */
    _Atomic uint16_t head; /* producer index                          */
    _Atomic uint16_t tail; /* consumer index                          */
} wpu_ring_t;

int wpu_ring_init(wpu_ring_t *r, uint8_t *storage, uint16_t cap);
void wpu_ring_reset(wpu_ring_t *r);
uint16_t wpu_ring_capacity(const wpu_ring_t *r);
uint16_t wpu_ring_count(const wpu_ring_t *r);
uint16_t wpu_ring_space(const wpu_ring_t *r);
uint16_t wpu_ring_write(wpu_ring_t *r, const uint8_t *src, uint16_t n);
uint16_t wpu_ring_read(wpu_ring_t *r, uint8_t *dst, uint16_t n);

/* --- WPU command/response state machine -------------------------------- */
enum wpu_parse_state {
    WPU_PS_HDR = 0,
    WPU_PS_PAYLOAD,
    WPU_PS_CRC
};

typedef struct wpu_proto_s wpu_proto_t;

/* Optional command hook (e.g. the wpu_mod_v1 RP2350 bridge in
 * firmware/wpu-runtime).  When a frame's type bit is set in `hook_mask`
 * (types < 64) and `hook` is non-NULL, the protocol offers the verified
 * frame to the hook first; the hook returns 1 when it handled the command
 * (and queued its own response via wpu_proto_send), 0 to fall through to
 * the built-in dispatch.  A NULL hook (the default) preserves the legacy
 * PING/CAPS/ECHO/RESET-only behaviour exactly. */
typedef int (*wpu_proto_hook_fn)(void *ctx, wpu_proto_t *p, wpu_ring_t *tx,
                                 uint8_t type, uint8_t seq,
                                 const uint8_t *payload, uint16_t len);

typedef struct wpu_proto_s {
    const wpu_board_t *board;
    uint8_t state;
    uint8_t hdr[WPU_HDR_LEN];
    uint8_t hdr_fill;
    uint8_t payload[WPU_PAYLOAD_MAX];
    uint16_t payload_fill;
    uint16_t payload_len;
    uint8_t crc_bytes[WPU_CRC_LEN];
    uint8_t crc_fill;
    uint8_t tx_seq;
    uint8_t last_status;
    uint32_t frames_ok;
    uint32_t frames_bad;
    uint32_t tx_dropped;
    uint32_t garbage_bytes;
    wpu_proto_hook_fn hook; /* NULL = legacy dispatch only */
    void *hook_ctx;
    uint64_t hook_mask;     /* bit t set => type t (<64) offered to hook */
} wpu_proto_t;

void wpu_proto_init(wpu_proto_t *p, const wpu_board_t *b);

/* Soft reset of the parser and counters (does not touch the rings). */
void wpu_proto_reset(wpu_proto_t *p);

/* Feed one received byte.  Valid frames are answered into `tx`; malformed
 * frames produce a WPU_T_FAULT frame and a resync.  A response that cannot
 * fit `tx` is dropped whole and counted (never split). */
void wpu_proto_feed(wpu_proto_t *p, uint8_t byte, wpu_ring_t *tx);

/* Drain up to `budget` bytes from `rx` through the parser.  Returns the
 * number of bytes consumed (bounded work per call). */
uint16_t wpu_proto_pump(wpu_proto_t *p, wpu_ring_t *rx, wpu_ring_t *tx,
                        uint16_t budget);

/* Queue one whole frame on `tx` (header + payload + CRC-16).  Returns 1
 * when queued, 0 when it did not fit (counted in tx_dropped, never split).
 * Payload length is clamped to WPU_PAYLOAD_MAX.  Used by the built-in
 * dispatch and by command hooks. */
int wpu_proto_send(wpu_proto_t *p, wpu_ring_t *tx, uint8_t type, uint8_t seq,
                   uint8_t status, const uint8_t *payload, uint16_t len);

#endif /* WPU_BSP_H */

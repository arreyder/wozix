/*
 * cogs_proto.h - clean-room Open CoGS register/protocol core.
 *
 * Implements the published $C0n0-$C0nF 16-register profile and frame
 * format [OPCODE][LEN_LO][LEN_HI][PAYLOAD] from the CoGS Technical
 * Reference Rev 52, as consolidated in
 * docs/research/open-cogs-phase0-audit.md sections 2.3 and 4.
 * Static allocation only: no malloc anywhere in this module.
 *
 * Phase 1 Slice 1A scope: register/FIFO/frame-parser skeleton and
 * host-testable bus model. Network command dispatch, slot ROM and
 * $C800 overlays are later phases. Open capability query on the guest
 * wire ($7F in the Phase 0 proposal) is NOT implemented here; it
 * requires an owner protocol amendment. Discovery in 1A is the
 * read-only VERSION=$86 signature plus this internal API.
 */
#ifndef COGS_PROTO_H
#define COGS_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cogs_pinmap.h"

/* Discovery identity. ID=$A2 at +5 matches stock presence detection.
 * VERSION=$86: bit 7 marks the Open CoGS class, low nibble 6 is
 * register-map generation 6 (superset of stock 4/5 semantics). Stock
 * fw 1.51 reports $04, fw 1.55 reports $05. */
#define COGS_OPEN_MAGIC 0x4F434753u /* "OCGS" */
#define COGS_ID_BYTE 0xA2u
#define COGS_OPEN_VERSION 0x86u
#define COGS_OPEN_REG_GENERATION 6u
#define COGS_VERSION_OPEN_BIT 0x80u

/* Capabilities actually implemented by this core (internal API). */
#define COGS_CAP_BUS_REGISTERS (1u << 0)
#define COGS_CAP_FIFO_RINGS (1u << 1)
#define COGS_CAP_FRAME_PARSER (1u << 2)
#define COGS_CAP_CANCEL_RESET (1u << 3)
#define COGS_CAP_DISCOVERY (1u << 4)

/* Bounded sizes (stock-compatible): host-to-card FIFO 4 KiB,
 * card-to-host FIFO 16 KiB, frames are [op][len_lo][len_hi][payload]
 * with host-to-card payload <= 2048 B and card-to-host <= 1024 B. */
#define COGS_H2C_FIFO_BYTES 4096u
#define COGS_C2H_FIFO_BYTES 16384u
#define COGS_FRAME_HEADER_BYTES 3u
#define COGS_FRAME_MAX_PAYLOAD 2048u
#define COGS_EVENT_MAX_PAYLOAD 1024u
#define COGS_BULK_THRESHOLD 512u

_Static_assert((COGS_H2C_FIFO_BYTES & (COGS_H2C_FIFO_BYTES - 1u)) == 0,
               "H2C FIFO size must be a power of two");
_Static_assert((COGS_C2H_FIFO_BYTES & (COGS_C2H_FIFO_BYTES - 1u)) == 0,
               "C2H FIFO size must be a power of two");
_Static_assert(COGS_FRAME_MAX_PAYLOAD == 2048u &&
                   COGS_EVENT_MAX_PAYLOAD == 1024u,
               "frame payload limit drift");

/* Error codes (negative, host/internal API only). */
#define COGS_OK 0
#define COGS_ERR_FULL (-1) /* ring full: apply backpressure */
#define COGS_ERR_EMPTY (-2) /* ring empty */
#define COGS_ERR_OVERSIZE (-3) /* frame payload over the bound */
#define COGS_ERR_STATE (-4) /* call made in the wrong state */
#define COGS_ERR_PARAM (-5) /* bad argument */

/* Register offsets within the 16-byte $C0n0-$C0nF window. */
enum cogs_reg {
    COGS_REG_DATA = 0, /* R/W FIFO byte */
    COGS_REG_STATUS = 1, /* R */
    COGS_REG_RXLO = 2, /* R, latches RXHI */
    COGS_REG_RXHI = 3, /* R */
    COGS_REG_CONTROL = 4, /* W pulses / R LINKQ */
    COGS_REG_ID = 5, /* R, always $A2 */
    COGS_REG_VERSION = 6, /* R, Open reports $86 */
    COGS_REG_BULK = 7, /* R, $FF when >=512 B queued */
    COGS_REG_CDA = 8, /* R/W parity */
    COGS_REG_VOLIO = 9, /* R/W parity */
    COGS_REG_SYNC = 10, /* R/W parser generation */
    COGS_REG_DATAW_L = 11, /* R wide-pop low byte */
    COGS_REG_DATAW_H = 12, /* R wide-pop high byte */
    COGS_REG_USTAT_H = 13, /* R/W handle / block count low */
    COGS_REG_USTAT_M = 14, /* R/W block count mid / ack */
    COGS_REG_USTAT_F = 15, /* R unit status flags */
    COGS_REG_COUNT = 16
};

/* STATUS bits. Bits 5 and 2-0 read 0. Reads have no side effects. */
#define COGS_STATUS_RX_AVAIL 0x80u /* card-to-host byte queued */
#define COGS_STATUS_TX_READY 0x40u /* host-to-card FIFO not full */
#define COGS_STATUS_LINK_UP 0x10u
#define COGS_STATUS_ERROR 0x08u /* sticky error */

/* CONTROL write pulses. Bits 4-7 select $C800 overlays (no-op in 1A). */
#define COGS_CONTROL_SOFT_RESET 0x01u /* flush both FIFOs, reset parser */
#define COGS_CONTROL_IRQ_ENABLE 0x02u /* reserved: never asserts /IRQ */
#define COGS_CONTROL_FLUSH_C2H 0x04u
#define COGS_CONTROL_FLUSH_H2C 0x08u /* also resets parser, bumps SYNC */

/*
 * Lock-free SPSC byte ring over caller-provided static storage.
 * Producer owns head, consumer owns tail; both are monotonic uint32_t
 * counters so full/empty differ by count without a separate flag.
 * The descriptor is published between cores with release/acquire
 * ordering by the platform layer; in this portable core the counters
 * are plain fields updated only by their owning side's API.
 */
typedef struct {
    uint8_t *storage;
    uint32_t mask; /* capacity - 1 (capacity is a power of two) */
    volatile uint32_t head; /* producer counter */
    volatile uint32_t tail; /* consumer counter */
    /* Paired cross-core flush generations (A2-4053). The single
     * requester (the core running reset/cancel) snapshots head into
     * flush_target, then bumps flush_req. Only the consumer applies
     * it (tail = target, never backwards) and copies flush_req into
     * flush_ack, so tail keeps exactly one writer and bytes pushed
     * after the request survive the flush. */
    volatile uint32_t flush_target;
    volatile uint32_t flush_req;
    volatile uint32_t flush_ack;
} cogs_ring_t;

/* Cross-core barrier: a real DMB on Arm (RP2350 Cortex-M33, both
 * cores share SRAM through the bus fabric), a compiler barrier on the
 * host where the pthread tests rely on x86/aarch64 host ordering. */
#ifndef COGS_BARRIER
#if defined(__arm__) || defined(__thumb__)
#define COGS_BARRIER() __asm__ __volatile__("dmb" ::: "memory")
#else
#define COGS_BARRIER() __asm__ __volatile__("" ::: "memory")
#endif
#endif

void cogs_ring_init(cogs_ring_t *ring, uint8_t *storage, uint32_t capacity);
uint32_t cogs_ring_count(const cogs_ring_t *ring);
uint32_t cogs_ring_free(const cogs_ring_t *ring);
bool cogs_ring_is_empty(const cogs_ring_t *ring);
bool cogs_ring_is_full(const cogs_ring_t *ring);
int cogs_ring_push(cogs_ring_t *ring, uint8_t byte); /* COGS_OK/ERR_FULL */
int cogs_ring_pop(cogs_ring_t *ring, uint8_t *byte_out); /* OK/ERR_EMPTY */
int cogs_ring_peek(const cogs_ring_t *ring, uint8_t *byte_out);
void cogs_ring_flush(cogs_ring_t *ring); /* request + apply (consumer/single context) */
void cogs_ring_flush_request(cogs_ring_t *ring); /* any core; single requester */
bool cogs_ring_flush_pending(const cogs_ring_t *ring);
/* Consumer looping contract: call cogs_ring_pop() or
 * cogs_ring_consumer_sync() unconditionally, never guarded behind
 * !cogs_ring_is_empty(). After a flush request on a full ring,
 * cogs_ring_is_empty()/cogs_ring_count() show the logical post-flush
 * view while cogs_ring_is_full()/cogs_ring_free() still reflect
 * physical occupancy until the consumer syncs; gating pop on
 * !is_empty would leave the producer permanently full. */
void cogs_ring_consumer_sync(cogs_ring_t *ring); /* consumer side only */

/* Frame parser states for [op][len_lo][len_hi][payload] on H2C. */
enum cogs_parser_state {
    COGS_PARSE_OPCODE = 0,
    COGS_PARSE_LEN_LO,
    COGS_PARSE_LEN_HI,
    COGS_PARSE_PAYLOAD,
};

/* Events returned by cogs_proto_feed(). */
enum cogs_parse_event {
    COGS_EVENT_NONE = 0, /* byte consumed, frame incomplete */
    COGS_EVENT_FRAME_READY, /* complete frame staged in the parser */
    COGS_EVENT_ERROR_OVERSIZE, /* length over bound; parser reset */
};

typedef struct {
    enum cogs_parser_state state;
    uint8_t opcode;
    uint16_t payload_len;
    uint16_t payload_pos;
    uint8_t payload[COGS_FRAME_MAX_PAYLOAD]; /* static, never malloc */
} cogs_parser_t;

/*
 * Whole device core state. All storage is embedded/static.
 * h2c: host (bus core) -> service core. c2h: service core -> host.
 * In the Phase 0 core split the bus side is Core 0 and the service
 * side is Core 1; this portable core models both ends for host tests.
 */
typedef struct {
    cogs_ring_t h2c;
    cogs_ring_t c2h;
    uint8_t h2c_storage[COGS_H2C_FIFO_BYTES];
    uint8_t c2h_storage[COGS_C2H_FIFO_BYTES];
    cogs_parser_t parser;
    volatile uint32_t generation; /* reset/cancel request generation (requester core) */
    volatile uint32_t generation_ack; /* acknowledged by the bus core */
    uint32_t sync; /* SYNC register generation */
    uint8_t rxhi_latch;
    bool error_sticky;
    bool link_up;
    uint8_t cda;
    uint8_t volio;
    uint8_t ustat_handle;
    uint32_t ustat_block_count;
    bool ustat_disk_switched;
    uint32_t late_write_tokens; /* PIO late-token sentinels discarded */
} cogs_dev_t;

void cogs_dev_init(cogs_dev_t *dev);
void cogs_dev_reset(cogs_dev_t *dev); /* flush FIFOs+parser, generation++ */
uint32_t cogs_caps(void); /* implemented-capability bitmask */
uint8_t cogs_legacy_caps(void); /* stock PING caps byte: 0 in Slice 1A */
bool cogs_version_is_steady(uint8_t version); /* not $00/$FF/$A2 */
bool cogs_version_is_open(uint8_t version); /* Open class bit set */

uint8_t cogs_reg_read(cogs_dev_t *dev, unsigned offset);
int cogs_reg_write(cogs_dev_t *dev, unsigned offset, uint8_t value);

/*
 * Feed one host-to-card byte into the dev parser. Returns an event.
 * On FRAME_READY the opcode/payload are staged in dev->parser and the
 * parser immediately re-arms for the next frame. Oversize lengths
 * reset the parser and set the sticky STATUS error bit.
 */
enum cogs_parse_event cogs_proto_feed(cogs_dev_t *dev, uint8_t byte);

/* Abort any partial frame, reset the parser, bump the generation. */
void cogs_proto_cancel(cogs_dev_t *dev);
/* Bus core: acknowledge the latest reset/cancel generation (applies
 * pending ring flushes on the rings it consumes). Returns true if a
 * new generation was observed. */
bool cogs_dev_ack_generation(cogs_dev_t *dev);
void cogs_parser_reset(cogs_parser_t *parser);

/* ---- Phase 1C: PIO write-sample hand-off (bus core) ----
 * cogs_data_write pushes the 8-bit sample, or COGS_PIO_LATE_TOKEN when
 * the write token arrived after ENBL rose. The sentinel is counted and
 * discarded: it never reaches cogs_reg_write or the H2C ring. Returns
 * COGS_OK, COGS_ERR_STATE (late token) or the cogs_reg_write result. */
#define COGS_PIO_LATE_TOKEN 0xFFFFFFFFu
int cogs_bus_write_sample(cogs_dev_t *dev, unsigned offset, uint32_t sample);

/* ---- Phase 1C / GH #86: OS-independent wire capability query ----
 * Guest sends frame [COGS_OP_CAPS][len=0]. The service core answers on
 * C2H with [COGS_OP_CAPS][len lo][len hi][payload] where the payload is
 * VERSION, REG_GENERATION, caps (u32 LE) and legacy caps byte. Read
 * only, bounded, no OS coupling. A non-empty request payload answers a
 * COGS_OP_ERROR frame with COGS_WIRE_ERR_PARAM. */
#define COGS_OP_CAPS 0x7Fu
#define COGS_OP_ERROR 0x7Eu
#define COGS_CAPS_PAYLOAD_BYTES 7u

/* Wire error codes (unsigned bytes in a COGS_OP_ERROR frame payload).
 * Stable across firmware revisions; portable SDKs map them to their
 * own errno space. */
#define COGS_WIRE_OK 0x00u
#define COGS_WIRE_ERR_PARAM 0x01u
#define COGS_WIRE_ERR_SPI 0x02u
#define COGS_WIRE_ERR_TIMEOUT 0x03u
#define COGS_WIRE_ERR_NOSOCK 0x04u
#define COGS_WIRE_ERR_STATE 0x05u
#define COGS_WIRE_ERR_CHIP 0x06u
#define COGS_WIRE_ERR_LINK 0x07u
#define COGS_WIRE_ERR_STALE 0x08u /* handle from an older generation */
#define COGS_WIRE_ERR_FULL 0x09u
#define COGS_WIRE_ERR_UNKNOWN 0xFFu

/* Map a cogs_w5500 (-1..-8) or COGS_ERR_* result to a wire byte. */
uint8_t cogs_wire_error_w5500(int w5500_result);
uint8_t cogs_wire_error_core(int core_result);
/* Push a response frame onto C2H atomically (all or nothing). */
int cogs_c2h_push_frame(cogs_dev_t *dev, uint8_t op, const uint8_t *payload,
                        uint16_t len);
/* Service core: handle a staged FRAME_READY for COGS_OP_CAPS. Returns
 * 1 if handled, 0 if the opcode is not a core opcode, <0 on C2H full. */
int cogs_proto_service_core_frame(cogs_dev_t *dev);

#endif /* COGS_PROTO_H */

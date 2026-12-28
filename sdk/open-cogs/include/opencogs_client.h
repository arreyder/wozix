/*
 * opencogs_client.h - portable, OS-independent Open CoGS client core
 * (GH #61 Phase 2A, GH #86 two-layer boundary).
 *
 * Layer 1 (this file + opencogs_client.c) speaks the Phase 1C wire
 * contract of firmware/open-cogs/include/cogs_proto.h:
 *   - read-only discovery: ID=$A2, VERSION=$86 (Open bit + reg gen 6)
 *   - $7F capability query, $7E error frames with COGS_WIRE_ERR_* bytes
 *   - framed [OP][LEN_LO][LEN_HI][PAYLOAD] send/recv, payload <= 2048
 *   - deadlines, cancel (CONTROL FLUSH_H2C|FLUSH_C2H), soft reset
 *     (CONTROL SOFT_RESET), SYNC generation tracking / stale handles
 *
 * Layer 2 is opencogs_bus_ops_t: the caller supplies register access
 * and a monotonic tick source. No OS headers, no fds, no scheduler, no
 * locks, no dynamic allocation. Builds with host C99 and 65C02
 * (mos-apple2-clang) without a kernel.
 *
 * The wire constants are restated here (not #included) so a guest
 * build needs no firmware headers; the host test asserts they match.
 */
#ifndef OPENCOGS_CLIENT_H
#define OPENCOGS_CLIENT_H

#include <stddef.h>
#include <stdint.h>

/* ---- Wire contract (mirrors cogs_proto.h Phase 1C) ---- */
#define OPENCOGS_REG_DATA 0u
#define OPENCOGS_REG_STATUS 1u
#define OPENCOGS_REG_CONTROL 4u
#define OPENCOGS_REG_ID 5u
#define OPENCOGS_REG_VERSION 6u
#define OPENCOGS_REG_SYNC 10u

#define OPENCOGS_ID_BYTE 0xA2u
#define OPENCOGS_OPEN_VERSION 0x86u
#define OPENCOGS_VERSION_OPEN_BIT 0x80u
#define OPENCOGS_REG_GENERATION 6u

#define OPENCOGS_STATUS_RX_AVAIL 0x80u
#define OPENCOGS_STATUS_TX_READY 0x40u
#define OPENCOGS_STATUS_LINK_UP 0x10u
#define OPENCOGS_STATUS_ERROR 0x08u

#define OPENCOGS_CONTROL_SOFT_RESET 0x01u
#define OPENCOGS_CONTROL_FLUSH_C2H 0x04u
#define OPENCOGS_CONTROL_FLUSH_H2C 0x08u

#define OPENCOGS_OP_CAPS 0x7Fu
#define OPENCOGS_OP_ERROR 0x7Eu
#define OPENCOGS_CAPS_PAYLOAD_BYTES 7u
#define OPENCOGS_FRAME_MAX_PAYLOAD 2048u

#define OPENCOGS_WIRE_OK 0x00u
#define OPENCOGS_WIRE_ERR_PARAM 0x01u
#define OPENCOGS_WIRE_ERR_STATE 0x05u
#define OPENCOGS_WIRE_ERR_STALE 0x08u
#define OPENCOGS_WIRE_ERR_FULL 0x09u

/* ---- Client result codes (negative; 0 = OK) ---- */
#define OPENCOGS_OK 0
#define OPENCOGS_E_PARAM (-1)    /* NULL / bad argument */
#define OPENCOGS_E_ABSENT (-2)   /* ID != $A2 (empty slot reads $FF) */
#define OPENCOGS_E_LEGACY (-3)   /* CoGS present but not Open gen 6 */
#define OPENCOGS_E_TIMEOUT (-4)  /* deadline expired */
#define OPENCOGS_E_PROTO (-5)    /* unexpected opcode / length */
#define OPENCOGS_E_OVERSIZE (-6) /* payload exceeds bound or buffer */
#define OPENCOGS_E_WIRE (-7)     /* card answered $7E; see last_wire_err */
#define OPENCOGS_E_STALE (-8)    /* handle from an older SYNC generation */
#define OPENCOGS_E_STATE (-9)    /* call before a successful probe */

/* ---- Layer 2: pluggable bus/time adapter ---- */
typedef struct {
    uint8_t (*read_reg)(void *ctx, uint8_t reg);
    void (*write_reg)(void *ctx, uint8_t reg, uint8_t val);
    uint32_t (*now_ticks)(void *ctx); /* monotonic, may wrap at 2^32 */
    void (*yield)(void *ctx);         /* optional; NULL = busy-wait */
} opencogs_bus_ops_t;

typedef struct {
    const opencogs_bus_ops_t *ops;
    void *ctx;
    uint8_t probed;
    uint8_t version;
    uint8_t reg_gen;
    uint8_t legacy_caps;
    uint32_t caps;
    uint8_t sync; /* SYNC generation snapshot (8-bit, wraps) */
    uint8_t last_wire_err;
} opencogs_client_t;

typedef struct {
    uint8_t gen; /* SYNC generation at open */
    uint8_t valid;
} opencogs_handle_t;

int opencogs_init(opencogs_client_t *cl, const opencogs_bus_ops_t *ops,
                  void *ctx);
/* Read-only: never writes a register. */
int opencogs_probe(opencogs_client_t *cl);
int opencogs_send(opencogs_client_t *cl, uint8_t op, const uint8_t *payload,
                  uint16_t len, uint32_t timeout_ticks);
int opencogs_recv(opencogs_client_t *cl, uint8_t *op_out, uint8_t *buf,
                  uint16_t cap, uint16_t *len_out, uint32_t timeout_ticks);
int opencogs_query_caps(opencogs_client_t *cl, uint32_t timeout_ticks);
int opencogs_cancel(opencogs_client_t *cl);
int opencogs_soft_reset(opencogs_client_t *cl);
int opencogs_handle_open(opencogs_client_t *cl, opencogs_handle_t *h);
int opencogs_handle_check(opencogs_client_t *cl, const opencogs_handle_t *h);

#endif /* OPENCOGS_CLIENT_H */

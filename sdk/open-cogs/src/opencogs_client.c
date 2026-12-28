/*
 * opencogs_client.c - portable Open CoGS client core (see header).
 * No OS headers, no malloc, no globals: all state lives in the caller's
 * opencogs_client_t.
 */
#include "opencogs_client.h"

#define RD(cl, r) ((cl)->ops->read_reg((cl)->ctx, (uint8_t)(r)))
#define WR(cl, r, v) ((cl)->ops->write_reg((cl)->ctx, (uint8_t)(r), (uint8_t)(v)))

int opencogs_init(opencogs_client_t *cl, const opencogs_bus_ops_t *ops,
                  void *ctx)
{
    if (cl == NULL || ops == NULL || ops->read_reg == NULL ||
        ops->write_reg == NULL || ops->now_ticks == NULL) {
        return OPENCOGS_E_PARAM;
    }
    cl->ops = ops;
    cl->ctx = ctx;
    cl->probed = 0;
    cl->version = 0;
    cl->reg_gen = 0;
    cl->legacy_caps = 0;
    cl->caps = 0;
    cl->sync = 0;
    cl->last_wire_err = OPENCOGS_WIRE_OK;
    return OPENCOGS_OK;
}

int opencogs_probe(opencogs_client_t *cl)
{
    uint8_t id;
    uint8_t ver;
    if (cl == NULL || cl->ops == NULL) {
        return OPENCOGS_E_PARAM;
    }
    cl->probed = 0;
    id = RD(cl, OPENCOGS_REG_ID);
    if (id != OPENCOGS_ID_BYTE) {
        return OPENCOGS_E_ABSENT;
    }
    ver = RD(cl, OPENCOGS_REG_VERSION);
    cl->version = ver;
    if (ver != OPENCOGS_OPEN_VERSION ||
        (ver & 0x0Fu) != OPENCOGS_REG_GENERATION) {
        return OPENCOGS_E_LEGACY; /* fail closed: no writes on legacy fw */
    }
    cl->reg_gen = (uint8_t)(ver & 0x0Fu);
    cl->sync = RD(cl, OPENCOGS_REG_SYNC);
    cl->probed = 1;
    return OPENCOGS_OK;
}

/* Wait until (STATUS & mask) != 0 or the deadline passes. Wrap-safe:
 * elapsed is computed as an unsigned difference. */
static int wait_status(opencogs_client_t *cl, uint8_t mask, uint32_t start,
                       uint32_t timeout_ticks)
{
    for (;;) {
        if ((RD(cl, OPENCOGS_REG_STATUS) & mask) != 0u) {
            return OPENCOGS_OK;
        }
        if ((uint32_t)(cl->ops->now_ticks(cl->ctx) - start) >= timeout_ticks) {
            return OPENCOGS_E_TIMEOUT;
        }
        if (cl->ops->yield != NULL) {
            cl->ops->yield(cl->ctx);
        }
    }
}

static int put_byte(opencogs_client_t *cl, uint8_t b, uint32_t start,
                    uint32_t timeout_ticks)
{
    int r = wait_status(cl, OPENCOGS_STATUS_TX_READY, start, timeout_ticks);
    if (r == OPENCOGS_OK) {
        WR(cl, OPENCOGS_REG_DATA, b);
    }
    return r;
}

static int get_byte(opencogs_client_t *cl, uint8_t *b, uint32_t start,
                    uint32_t timeout_ticks)
{
    int r = wait_status(cl, OPENCOGS_STATUS_RX_AVAIL, start, timeout_ticks);
    if (r == OPENCOGS_OK) {
        *b = RD(cl, OPENCOGS_REG_DATA);
    }
    return r;
}

int opencogs_send(opencogs_client_t *cl, uint8_t op, const uint8_t *payload,
                  uint16_t len, uint32_t timeout_ticks)
{
    uint32_t start;
    uint16_t i;
    int r;
    if (cl == NULL || cl->ops == NULL || (len != 0u && payload == NULL)) {
        return OPENCOGS_E_PARAM;
    }
    if (!cl->probed) {
        return OPENCOGS_E_STATE;
    }
    if (len > OPENCOGS_FRAME_MAX_PAYLOAD) {
        return OPENCOGS_E_OVERSIZE; /* rejected before any bus write */
    }
    start = cl->ops->now_ticks(cl->ctx);
    r = put_byte(cl, op, start, timeout_ticks);
    if (r == OPENCOGS_OK) {
        r = put_byte(cl, (uint8_t)(len & 0xFFu), start, timeout_ticks);
    }
    if (r == OPENCOGS_OK) {
        r = put_byte(cl, (uint8_t)(len >> 8), start, timeout_ticks);
    }
    for (i = 0; r == OPENCOGS_OK && i < len; i++) {
        r = put_byte(cl, payload[i], start, timeout_ticks);
    }
    return r;
}

int opencogs_recv(opencogs_client_t *cl, uint8_t *op_out, uint8_t *buf,
                  uint16_t cap, uint16_t *len_out, uint32_t timeout_ticks)
{
    uint32_t start;
    uint8_t op = 0;
    uint8_t lo = 0;
    uint8_t hi = 0;
    uint16_t len;
    uint16_t i;
    int r;
    if (cl == NULL || cl->ops == NULL || op_out == NULL || len_out == NULL ||
        (cap != 0u && buf == NULL)) {
        return OPENCOGS_E_PARAM;
    }
    if (!cl->probed) {
        return OPENCOGS_E_STATE;
    }
    *len_out = 0;
    start = cl->ops->now_ticks(cl->ctx);
    r = get_byte(cl, &op, start, timeout_ticks);
    if (r == OPENCOGS_OK) {
        r = get_byte(cl, &lo, start, timeout_ticks);
    }
    if (r == OPENCOGS_OK) {
        r = get_byte(cl, &hi, start, timeout_ticks);
    }
    if (r != OPENCOGS_OK) {
        return r;
    }
    len = (uint16_t)(lo | ((uint16_t)hi << 8));
    *op_out = op;
    if (len > OPENCOGS_FRAME_MAX_PAYLOAD || len > cap) {
        /* Resynchronise: drop the rest of the C2H stream. */
        WR(cl, OPENCOGS_REG_CONTROL, OPENCOGS_CONTROL_FLUSH_C2H);
        return OPENCOGS_E_OVERSIZE;
    }
    for (i = 0; i < len; i++) {
        r = get_byte(cl, &buf[i], start, timeout_ticks);
        if (r != OPENCOGS_OK) {
            return r; /* truncated frame */
        }
    }
    *len_out = len;
    if (op == OPENCOGS_OP_ERROR) {
        cl->last_wire_err = len == 1u ? buf[0] : 0xFFu;
        return len == 1u ? OPENCOGS_E_WIRE : OPENCOGS_E_PROTO;
    }
    return OPENCOGS_OK;
}

int opencogs_query_caps(opencogs_client_t *cl, uint32_t timeout_ticks)
{
    uint8_t p[OPENCOGS_CAPS_PAYLOAD_BYTES];
    uint8_t op;
    uint16_t len;
    int r = opencogs_send(cl, OPENCOGS_OP_CAPS, NULL, 0u, timeout_ticks);
    if (r != OPENCOGS_OK) {
        return r;
    }
    r = opencogs_recv(cl, &op, p, (uint16_t)sizeof(p), &len, timeout_ticks);
    if (r != OPENCOGS_OK) {
        return r;
    }
    if (op != OPENCOGS_OP_CAPS || len != OPENCOGS_CAPS_PAYLOAD_BYTES ||
        p[0] != OPENCOGS_OPEN_VERSION || p[1] != OPENCOGS_REG_GENERATION) {
        return OPENCOGS_E_PROTO;
    }
    cl->caps = (uint32_t)p[2] | ((uint32_t)p[3] << 8) |
               ((uint32_t)p[4] << 16) | ((uint32_t)p[5] << 24);
    cl->legacy_caps = p[6];
    return OPENCOGS_OK;
}

int opencogs_cancel(opencogs_client_t *cl)
{
    if (cl == NULL || cl->ops == NULL) {
        return OPENCOGS_E_PARAM;
    }
    if (!cl->probed) {
        return OPENCOGS_E_STATE;
    }
    /* Phase 1C has no dedicated CANCEL bit: FLUSH_H2C aborts the
     * partial frame (parser reset, SYNC++) and FLUSH_C2H drops replies. */
    WR(cl, OPENCOGS_REG_CONTROL,
       OPENCOGS_CONTROL_FLUSH_H2C | OPENCOGS_CONTROL_FLUSH_C2H);
    cl->sync = RD(cl, OPENCOGS_REG_SYNC);
    return OPENCOGS_OK;
}

int opencogs_soft_reset(opencogs_client_t *cl)
{
    if (cl == NULL || cl->ops == NULL) {
        return OPENCOGS_E_PARAM;
    }
    if (!cl->probed) {
        return OPENCOGS_E_STATE;
    }
    WR(cl, OPENCOGS_REG_CONTROL, OPENCOGS_CONTROL_SOFT_RESET);
    cl->sync = RD(cl, OPENCOGS_REG_SYNC);
    cl->last_wire_err = OPENCOGS_WIRE_OK;
    return OPENCOGS_OK;
}

int opencogs_handle_open(opencogs_client_t *cl, opencogs_handle_t *h)
{
    if (cl == NULL || cl->ops == NULL || h == NULL) {
        return OPENCOGS_E_PARAM;
    }
    if (!cl->probed) {
        return OPENCOGS_E_STATE;
    }
    cl->sync = RD(cl, OPENCOGS_REG_SYNC);
    h->gen = cl->sync;
    h->valid = 1;
    return OPENCOGS_OK;
}

int opencogs_handle_check(opencogs_client_t *cl, const opencogs_handle_t *h)
{
    if (cl == NULL || cl->ops == NULL || h == NULL || !h->valid) {
        return OPENCOGS_E_PARAM;
    }
    if (!cl->probed) {
        return OPENCOGS_E_STATE;
    }
    if (RD(cl, OPENCOGS_REG_SYNC) != h->gen) {
        cl->last_wire_err = OPENCOGS_WIRE_ERR_STALE;
        return OPENCOGS_E_STALE;
    }
    return OPENCOGS_OK;
}

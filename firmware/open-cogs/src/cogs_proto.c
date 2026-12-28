/*
 * cogs_proto.c - portable clean-room Open CoGS register/protocol core.
 * Compiles for host GCC and for arm-none-eabi (no platform headers).
 * Static allocation only; no malloc, no locks on the read path.
 */
#include "cogs_proto.h"

#include <string.h>

/* ---- SPSC ring ---- */

void cogs_ring_init(cogs_ring_t *ring, uint8_t *storage, uint32_t capacity)
{
    ring->storage = storage;
    ring->mask = capacity - 1u;
    ring->head = 0;
    ring->tail = 0;
    ring->flush_target = 0;
    ring->flush_req = 0;
    ring->flush_ack = 0;
}

void cogs_ring_flush_request(cogs_ring_t *ring)
{
    ring->flush_target = ring->head;
    COGS_BARRIER();
    ring->flush_req = ring->flush_req + 1u;
}

bool cogs_ring_flush_pending(const cogs_ring_t *ring)
{
    return ring->flush_req != ring->flush_ack;
}

void cogs_ring_consumer_sync(cogs_ring_t *ring)
{
    uint32_t req = ring->flush_req;
    if (req == ring->flush_ack) {
        return;
    }
    COGS_BARRIER();
    uint32_t target = ring->flush_target;
    uint32_t tail = ring->tail;
    /* Never move tail backwards: the consumer may already be past
     * the snapshot, which would replay bytes. */
    if ((int32_t)(target - tail) > 0) {
        ring->tail = target;
    }
    COGS_BARRIER();
    ring->flush_ack = req;
}

static uint32_t ring_used(const cogs_ring_t *ring)
{
    return ring->head - ring->tail; /* physical occupancy */
}

/* Logical count: bytes the consumer will still deliver. */
uint32_t cogs_ring_count(const cogs_ring_t *ring)
{
    uint32_t tail = ring->tail;
    if (cogs_ring_flush_pending(ring)) {
        COGS_BARRIER();
        uint32_t target = ring->flush_target;
        if ((int32_t)(target - tail) > 0) {
            tail = target;
        }
    }
    COGS_BARRIER();
    uint32_t head = ring->head;
    uint32_t count = head - tail;
    return (int32_t)count > 0 ? count : 0u;
}

/* Producer view is physical (conservative until the consumer acks). */
uint32_t cogs_ring_free(const cogs_ring_t *ring)
{
    return (ring->mask + 1u) - ring_used(ring);
}

bool cogs_ring_is_empty(const cogs_ring_t *ring)
{
    return cogs_ring_count(ring) == 0u;
}

bool cogs_ring_is_full(const cogs_ring_t *ring)
{
    return ring_used(ring) == ring->mask + 1u;
}

int cogs_ring_push(cogs_ring_t *ring, uint8_t byte)
{
    if (cogs_ring_is_full(ring)) {
        return COGS_ERR_FULL;
    }
    ring->storage[ring->head & ring->mask] = byte;
    COGS_BARRIER(); /* publish the byte before the counter */
    ring->head = ring->head + 1u;
    return COGS_OK;
}

int cogs_ring_pop(cogs_ring_t *ring, uint8_t *byte_out)
{
    if (byte_out == NULL) {
        return COGS_ERR_PARAM;
    }
    cogs_ring_consumer_sync(ring);
    if (ring->head == ring->tail) {
        return COGS_ERR_EMPTY;
    }
    COGS_BARRIER();
    *byte_out = ring->storage[ring->tail & ring->mask];
    COGS_BARRIER();
    ring->tail = ring->tail + 1u;
    return COGS_OK;
}

int cogs_ring_peek(const cogs_ring_t *ring, uint8_t *byte_out)
{
    if (byte_out == NULL) {
        return COGS_ERR_PARAM;
    }
    uint32_t tail = ring->tail;
    if (cogs_ring_flush_pending(ring)) {
        COGS_BARRIER();
        uint32_t target = ring->flush_target;
        if ((int32_t)(target - tail) > 0) {
            tail = target; /* const view of the pending flush */
        }
    }
    COGS_BARRIER();
    uint32_t head = ring->head;
    if ((int32_t)(head - tail) <= 0) {
        return COGS_ERR_EMPTY;
    }
    COGS_BARRIER();
    *byte_out = ring->storage[tail & ring->mask];
    return COGS_OK;
}

void cogs_ring_flush(cogs_ring_t *ring)
{
    cogs_ring_flush_request(ring);
    cogs_ring_consumer_sync(ring);
}

/* ---- Device core ---- */

void cogs_parser_reset(cogs_parser_t *parser)
{
    parser->state = COGS_PARSE_OPCODE;
    parser->opcode = 0;
    parser->payload_len = 0;
    parser->payload_pos = 0;
    memset(parser->payload, 0, sizeof(parser->payload));
}

void cogs_dev_init(cogs_dev_t *dev)
{
    memset(dev, 0, sizeof(*dev));
    cogs_ring_init(&dev->h2c, dev->h2c_storage, COGS_H2C_FIFO_BYTES);
    cogs_ring_init(&dev->c2h, dev->c2h_storage, COGS_C2H_FIFO_BYTES);
    cogs_parser_reset(&dev->parser);
    dev->generation = 0;
    dev->sync = 0;
}

void cogs_dev_reset(cogs_dev_t *dev)
{
    /* Cross-core safe: request only; each ring's consumer applies the
     * flush at its next pop/sync, so neither core writes the other's
     * counter. Logical counts read empty immediately. */
    cogs_ring_flush_request(&dev->h2c);
    cogs_ring_flush_request(&dev->c2h);
    cogs_parser_reset(&dev->parser);
    COGS_BARRIER();
    dev->generation++;
    dev->error_sticky = false;
    dev->rxhi_latch = 0;
}

void cogs_proto_cancel(cogs_dev_t *dev)
{
    cogs_parser_reset(&dev->parser);
    COGS_BARRIER();
    dev->generation++;
}

bool cogs_dev_ack_generation(cogs_dev_t *dev)
{
    uint32_t gen = dev->generation;
    if (gen == dev->generation_ack) {
        return false;
    }
    COGS_BARRIER();
    cogs_ring_consumer_sync(&dev->c2h); /* bus core consumes C2H */
    dev->generation_ack = gen;
    return true;
}

uint32_t cogs_caps(void)
{
    return COGS_CAP_BUS_REGISTERS | COGS_CAP_FIFO_RINGS |
           COGS_CAP_FRAME_PARSER | COGS_CAP_CANCEL_RESET |
           COGS_CAP_DISCOVERY;
}

uint8_t cogs_legacy_caps(void)
{
    /* Stock PING caps bits (NET/TLS/HTTP/HASH/RANDOM/JSON/NONCE/
     * NETTOOLS) are set only when those services exist. Slice 1A
     * implements none of them, so the byte honestly reads zero. */
    return 0;
}

bool cogs_version_is_steady(uint8_t version)
{
    return version != 0x00u && version != 0xFFu && version != COGS_ID_BYTE;
}

bool cogs_version_is_open(uint8_t version)
{
    return (version & COGS_VERSION_OPEN_BIT) != 0;
}

static uint8_t cogs_status(const cogs_dev_t *dev)
{
    uint8_t status = 0;
    if (!cogs_ring_is_empty(&dev->c2h)) {
        status |= (uint8_t)COGS_STATUS_RX_AVAIL;
    }
    if (!cogs_ring_is_full(&dev->h2c)) {
        status |= (uint8_t)COGS_STATUS_TX_READY;
    }
    if (dev->link_up) {
        status |= (uint8_t)COGS_STATUS_LINK_UP;
    }
    if (dev->error_sticky) {
        status |= (uint8_t)COGS_STATUS_ERROR;
    }
    return status;
}

uint8_t cogs_reg_read(cogs_dev_t *dev, unsigned offset)
{
    uint8_t byte = 0;
    switch (offset) {
    case COGS_REG_DATA:
        /* Pop card-to-host; $00 when empty (hosts gate on STATUS). */
        (void)cogs_ring_pop(&dev->c2h, &byte);
        return byte;
    case COGS_REG_STATUS:
        return cogs_status(dev); /* side-effect free */
    case COGS_REG_RXLO: {
        /* Single snapshot: producer pushes across a 256-byte
         * boundary must never tear the RXHI/RXLO pair. */
        uint32_t cnt = cogs_ring_count(&dev->c2h);
        dev->rxhi_latch = (uint8_t)((cnt >> 8) & 0xFFu);
        return (uint8_t)(cnt & 0xFFu);
    }
    case COGS_REG_RXHI:
        return dev->rxhi_latch;
    case COGS_REG_CONTROL:
        return dev->link_up ? 1u : 0u; /* LINKQ */
    case COGS_REG_ID:
        return (uint8_t)COGS_ID_BYTE;
    case COGS_REG_VERSION:
        return (uint8_t)COGS_OPEN_VERSION;
    case COGS_REG_BULK:
        return cogs_ring_count(&dev->c2h) >= COGS_BULK_THRESHOLD ? 0xFFu
                                                                    : 0x00u;
    case COGS_REG_CDA:
        return dev->cda;
    case COGS_REG_VOLIO:
        return dev->volio;
    case COGS_REG_SYNC:
        return (uint8_t)(dev->sync & 0xFFu);
    case COGS_REG_DATAW_L:
    case COGS_REG_DATAW_H:
        /* Slice 1A model: wide window pops the same card-to-host
         * stream. Stock keeps a separate re-issue-guarded stream;
         * that split is Phase 1 hardening, not 1A skeleton. */
        (void)cogs_ring_pop(&dev->c2h, &byte);
        return byte;
    case COGS_REG_USTAT_H:
        return (uint8_t)(dev->ustat_block_count & 0xFFu);
    case COGS_REG_USTAT_M:
        return (uint8_t)((dev->ustat_block_count >> 8) & 0xFFu);
    case COGS_REG_USTAT_F: {
        uint8_t flags = 0;
        if (dev->ustat_handle <= 8u) {
            flags |= 0x80u; /* valid */
        }
        if (((dev->ustat_block_count >> 16) & 1u) != 0) {
            flags |= 0x04u;
        }
        if (dev->ustat_disk_switched) {
            flags |= 0x02u;
        }
        return flags;
    }
    default:
        return 0;
    }
}

int cogs_reg_write(cogs_dev_t *dev, unsigned offset, uint8_t value)
{
    switch (offset) {
    case COGS_REG_DATA: {
        int rc = cogs_ring_push(&dev->h2c, value);
        if (rc != COGS_OK) {
            dev->error_sticky = true; /* backpressure via TX_READY=0 */
        }
        return rc;
    }
    case COGS_REG_CONTROL:
        if ((value & COGS_CONTROL_FLUSH_H2C) != 0) {
            cogs_ring_flush_request(&dev->h2c); /* Core 1 consumes */
            cogs_parser_reset(&dev->parser);
            dev->sync++;
        }
        if ((value & COGS_CONTROL_FLUSH_C2H) != 0) {
            /* The bus core handling this register write is the sole
             * consumer of c2h, so apply the flush synchronously and
             * release a full ring's physical tail immediately. */
            cogs_ring_flush(&dev->c2h);
        }
        if ((value & COGS_CONTROL_SOFT_RESET) != 0) {
            cogs_dev_reset(dev);
            dev->sync++;
        }
        /* IRQ-enable bit is reserved (never asserts /IRQ); overlay
         * bits 4-7 are no-ops until the $C800 window exists. */
        return COGS_OK;
    case COGS_REG_CDA:
        dev->cda = value;
        return COGS_OK;
    case COGS_REG_VOLIO:
        dev->volio = value;
        return COGS_OK;
    case COGS_REG_SYNC:
        return COGS_OK; /* installer trace write: no state change */
    case COGS_REG_USTAT_H:
        dev->ustat_handle = value;
        return COGS_OK;
    case COGS_REG_USTAT_M:
        dev->ustat_disk_switched = false; /* write acknowledges switch */
        return COGS_OK;
    default:
        return COGS_OK; /* read-only offsets ignore writes */
    }
}

enum cogs_parse_event cogs_proto_feed(cogs_dev_t *dev, uint8_t byte)
{
    cogs_parser_t *parser = &dev->parser;
    switch (parser->state) {
    case COGS_PARSE_OPCODE:
        parser->opcode = byte;
        parser->state = COGS_PARSE_LEN_LO;
        return COGS_EVENT_NONE;
    case COGS_PARSE_LEN_LO:
        parser->payload_len = byte;
        parser->state = COGS_PARSE_LEN_HI;
        return COGS_EVENT_NONE;
    case COGS_PARSE_LEN_HI:
        parser->payload_len |= (uint16_t)((uint16_t)byte << 8);
        if (parser->payload_len > COGS_FRAME_MAX_PAYLOAD) {
            dev->error_sticky = true;
            cogs_parser_reset(parser);
            return COGS_EVENT_ERROR_OVERSIZE;
        }
        parser->payload_pos = 0;
        if (parser->payload_len == 0) {
            parser->state = COGS_PARSE_OPCODE;
            return COGS_EVENT_FRAME_READY;
        }
        parser->state = COGS_PARSE_PAYLOAD;
        return COGS_EVENT_NONE;
    case COGS_PARSE_PAYLOAD:
        parser->payload[parser->payload_pos++] = byte;
        if (parser->payload_pos >= parser->payload_len) {
            uint16_t len = parser->payload_len;
            uint8_t opcode = parser->opcode;
            /* Payload stays staged in parser[] for the caller; only
             * the framing cursor re-arms. Caller must consume the
             * frame before feeding the next one. */
            parser->state = COGS_PARSE_OPCODE;
            parser->payload_len = len;
            parser->opcode = opcode;
            parser->payload_pos = len;
            return COGS_EVENT_FRAME_READY;
        }
        return COGS_EVENT_NONE;
    default:
        cogs_parser_reset(parser);
        return COGS_EVENT_ERROR_OVERSIZE;
    }
}

/* ---- Phase 1C ---- */
int cogs_bus_write_sample(cogs_dev_t *dev, unsigned offset, uint32_t sample)
{
    if (sample == COGS_PIO_LATE_TOKEN) {
        dev->late_write_tokens++;
        return COGS_ERR_STATE;
    }
    return cogs_reg_write(dev, offset, (uint8_t)sample);
}

uint8_t cogs_wire_error_w5500(int r)
{
    if (r >= 0) {
        return COGS_WIRE_OK;
    }
    if (r >= -8) {
        return (uint8_t)(-r); /* -1..-8 align with COGS_WIRE_ERR_* */
    }
    return COGS_WIRE_ERR_UNKNOWN;
}

uint8_t cogs_wire_error_core(int r)
{
    switch (r) {
    case COGS_OK:
        return COGS_WIRE_OK;
    case COGS_ERR_FULL:
        return COGS_WIRE_ERR_FULL;
    case COGS_ERR_OVERSIZE:
    case COGS_ERR_PARAM:
        return COGS_WIRE_ERR_PARAM;
    case COGS_ERR_STATE:
        return COGS_WIRE_ERR_STATE;
    default:
        return COGS_WIRE_ERR_UNKNOWN;
    }
}

int cogs_c2h_push_frame(cogs_dev_t *dev, uint8_t op, const uint8_t *payload,
                        uint16_t len)
{
    uint16_t i;
    if (len > COGS_FRAME_MAX_PAYLOAD || (len != 0u && payload == NULL)) {
        return COGS_ERR_PARAM;
    }
    if (cogs_ring_free(&dev->c2h) < (uint32_t)len + COGS_FRAME_HEADER_BYTES) {
        return COGS_ERR_FULL;
    }
    (void)cogs_ring_push(&dev->c2h, op);
    (void)cogs_ring_push(&dev->c2h, (uint8_t)(len & 0xFFu));
    (void)cogs_ring_push(&dev->c2h, (uint8_t)(len >> 8));
    for (i = 0; i < len; i++) {
        (void)cogs_ring_push(&dev->c2h, payload[i]);
    }
    return COGS_OK;
}

int cogs_proto_service_core_frame(cogs_dev_t *dev)
{
    uint8_t p[COGS_CAPS_PAYLOAD_BYTES];
    uint32_t caps;
    int r;
    if (dev->parser.opcode != COGS_OP_CAPS) {
        return 0;
    }
    if (dev->parser.payload_len != 0u) {
        uint8_t e = COGS_WIRE_ERR_PARAM;
        r = cogs_c2h_push_frame(dev, COGS_OP_ERROR, &e, 1u);
        return r == COGS_OK ? 1 : r;
    }
    caps = cogs_caps();
    p[0] = COGS_OPEN_VERSION;
    p[1] = COGS_OPEN_REG_GENERATION;
    p[2] = (uint8_t)caps;
    p[3] = (uint8_t)(caps >> 8);
    p[4] = (uint8_t)(caps >> 16);
    p[5] = (uint8_t)(caps >> 24);
    p[6] = cogs_legacy_caps();
    r = cogs_c2h_push_frame(dev, COGS_OP_CAPS, p, COGS_CAPS_PAYLOAD_BYTES);
    return r == COGS_OK ? 1 : r;
}

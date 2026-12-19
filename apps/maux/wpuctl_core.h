/* wpuctl_core.h — 65C02-safe WPU client wire logic (A2-1567).
 *
 * The constants below are pinned to the exact 3edc5edd ABI:
 * firmware/wpu-rp2350/include/wpu_abi.h (frames, CRC-16/CCITT-FALSE,
 * CAPS payload) and firmware/wpu-runtime/include/wpu_rp2350_bridge.h
 * (LOAD_BEGIN/CHUNK/END, EXEC, UNLOAD opcodes and BST_* statuses).
 * They are duplicated (not #included) because wpu_bsp.h needs <stdatomic.h>,
 * which the 16-bit guest toolchain must not pull in; the HOST loopback
 * test asserts every value against the firmware headers.
 *
 * All counters are uint16_t/uint32_t with explicit widths so the same
 * header is safe under 16-bit guest int and on the 64-bit host.
 * No dynamic allocation; frame buffers are caller-owned statics.
 */
#ifndef WPUCTL_CORE_H
#define WPUCTL_CORE_H

#include <fcntl.h>
#include <stddef.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>

/* --- pinned wire constants (wpu_abi.h) --- */
#define WCTL_MAGIC0 0x57u /* 'W' */
#define WCTL_MAGIC1 0x50u /* 'P' */
#define WCTL_WIRE_VERSION 0x01u
#define WCTL_HDR_LEN 8u
#define WCTL_CRC_LEN 2u
#define WCTL_PAYLOAD_MAX 256u
#define WCTL_FRAME_MAX (WCTL_HDR_LEN + WCTL_PAYLOAD_MAX + WCTL_CRC_LEN)
#define WCTL_RSP_BIT 0x80u
#define WCTL_T_PING 0x01u
#define WCTL_T_CAPS 0x02u
#define WCTL_T_PONG (WCTL_RSP_BIT | WCTL_T_PING)
#define WCTL_T_CAPS_RSP (WCTL_RSP_BIT | WCTL_T_CAPS)
#define WCTL_T_FAULT 0xF0u
#define WCTL_ST_OK 0x00u
#define WCTL_CAPS_PAYLOAD_LEN 20u
#define WCTL_CAPS_OFF_BOARD_ID 0u
#define WCTL_CAPS_OFF_ABI 2u
#define WCTL_CAPS_OFF_CAPS 4u
#define WCTL_CAPS_OFF_MAX_FRAME 8u
#define WCTL_CAPS_OFF_TX_RING 10u
#define WCTL_CAPS_OFF_RX_RING 12u
#define WCTL_CAPS_OFF_SLOT 14u
#define WCTL_CAPS_OFF_FLAGS 15u
#define WCTL_CAPS_OFF_CLOCK_KHZ 16u

/* --- pinned bridge constants (wpu_rp2350_bridge.h) --- */
#define WCTL_BR_LOAD_BEGIN 0x20u
#define WCTL_BR_LOAD_CHUNK 0x21u
#define WCTL_BR_LOAD_END 0x22u
#define WCTL_BR_EXEC 0x23u
#define WCTL_BR_UNLOAD 0x24u
#define WCTL_BR_LIST_MODULES 0x26u /* A2-1571 */
#define WCTL_OP_LIST_MODULES WCTL_BR_LIST_MODULES
#define WCTL_BST_BAD_PAYLOAD 0x28u
/* A2-1598 multi-frame EXEC staging (bridge opcodes 0x27..0x29). */
#define WCTL_BR_EXEC_BEGIN 0x27u
#define WCTL_BR_EXEC_CHUNK 0x28u
#define WCTL_BR_EXEC_END 0x29u
#define WCTL_BR_EXEC_READ 0x2Au /* staged output drain (A2-1602) */
#define WCTL_EXEC_STREAM_MAX 4096u /* staged EXEC input ceiling */
#define WCTL_EXEC_OUT_STREAM_MAX 4096u /* staged EXEC output ceiling */
#define WCTL_EXEC_READ_MAX 248u /* EXEC_READ data bytes per frame */
#define WCTL_EXEC_CHUNK_MAX 250u   /* EXEC_CHUNK data bytes per frame */
#define WCTL_HOST_INPUT_LEN 6u     /* host call: staged input length */
#define WCTL_CAP_INPUT_LEN (1u << 5)
#define WCTL_LIST_ENTRY_LEN 10u
#define WCTL_LIST_OFF_MOD_ID 0u
#define WCTL_LIST_OFF_CODE_SIZE 4u
#define WCTL_LIST_OFF_EXEC_COUNT 6u
#define WCTL_LIST_OFF_FLAGS 8u
#define WCTL_LIST_OFF_SLOT 9u
#define WCTL_LIST_FLAG_LOADED 0x01u
#define WCTL_BR_RSP(t) ((uint8_t)(WCTL_RSP_BIT | (t)))
#define WCTL_BST_OK 0x00u
#define WCTL_BST_NO_MODULE 0x20u
#define WCTL_BST_VERIFY 0x24u
#define WCTL_BST_FUEL 0x26u
#define WCTL_CHUNK_DATA_MAX 250u /* payload: offset u16 + data */
#define WCTL_EXEC_IN_MAX (WCTL_PAYLOAD_MAX - 8u)
#define WCTL_EXEC_OUT_MAX (WCTL_PAYLOAD_MAX - 4u)
#define WCTL_MOD_MAX 4208u
#define WCTL_MOD_ID_OFF 8u /* wpu_mod_v1 header: module_id u32 LE */

/* --- pinned trace-service constants (wpu_trace_svc.h, A2-1589) --- *
 * WSP_SVC_TRACE: TRACE_ARM/STATUS/DRAIN_CHUNK/RESET over the same wire.
 * Layouts and status codes are duplicated (see the header comment for
 * why) and pinned by the HOST loopback test against the firmware header. */
#define WCTL_CAP_TRACE (1u << 10) /* CAPS bit: trace relay present */
#define WCTL_TR_ARM 0x30u
#define WCTL_TR_STATUS 0x31u
#define WCTL_TR_DRAIN 0x32u
#define WCTL_TR_RESET 0x33u
#define WCTL_TR_RSP(t) ((uint8_t)(WCTL_RSP_BIT | (t)))
#define WCTL_TRST_OK 0x00u
#define WCTL_TRST_BAD_PAYLOAD 0x40u
#define WCTL_TRST_BAD_FILTER 0x41u
#define WCTL_TRST_BAD_INDEX 0x42u
#define WCTL_TRST_BAD_CHUNK 0x43u
#define WCTL_TR_ARM_LEN 15u
#define WCTL_TR_ARM_OFF_ADDR_EN 0u
#define WCTL_TR_ARM_OFF_ADDR_LO 1u
#define WCTL_TR_ARM_OFF_ADDR_HI 3u
#define WCTL_TR_ARM_OFF_IO_MODE 5u
#define WCTL_TR_ARM_OFF_REQ_MASK 6u
#define WCTL_TR_ARM_OFF_REQ_VALUE 7u
#define WCTL_TR_ARM_OFF_TRIG_MODE 8u
#define WCTL_TR_ARM_OFF_TRIG_MASK 9u
#define WCTL_TR_ARM_OFF_TRIG_VAL 10u
#define WCTL_TR_ARM_OFF_WINDOW 11u
#define WCTL_TR_FIELD_ADDR_RANGE 1u
#define WCTL_TR_FIELD_IO_MODE 2u
#define WCTL_TR_FIELD_TRIG_MODE 3u
#define WCTL_TR_STATUS_LEN 56u
#define WCTL_TR_ST_OFF_ARMED 0u
#define WCTL_TR_ST_OFF_LAST_ERR 1u
#define WCTL_TR_ST_OFF_CAPACITY 2u
#define WCTL_TR_ST_OFF_COUNT 4u
#define WCTL_TR_ST_OFF_MAX_CHUNK 6u
#define WCTL_TR_ST_OFF_TOTAL_CYC 8u
#define WCTL_TR_ST_OFF_DROPPED 16u
#define WCTL_TR_ST_OFF_TRIGGERS 24u
#define WCTL_TR_ST_OFF_SEEN 32u
#define WCTL_TR_ST_OFF_FILTERED 40u
#define WCTL_TR_ST_OFF_CAPTURED 48u
#define WCTL_TR_DRAIN_REQ_LEN 5u
#define WCTL_TR_DRAIN_RSP_HDR 8u
#define WCTL_TR_DRAIN_MAX_RECORDS 31u
#define WCTL_TR_RECORD_LEN 8u
#define WCTL_TR_HEADER_LEN 48u
#define WCTL_TR_MAGIC_U32 0x32525441u /* 'A2TR' little-endian */
#define WCTL_TR_FORMAT_VERSION 0x0001u

/* A2F_FLAG_* subset used by the trace CLI filter options. */
#define WCTL_TR_FLAG_WRITE 0x01u
#define WCTL_TR_FLAG_SYNC 0x02u
#define WCTL_TR_FLAG_IRQ 0x04u

/* a2f_io_mode_t / a2f_trigger_mode_t values. */
#define WCTL_TR_IO_ANY 0u
#define WCTL_TR_IO_ONLY_C0XX 1u
#define WCTL_TR_IO_EXCLUDE_C0XX 2u
#define WCTL_TR_TRIG_OFF 0u
#define WCTL_TR_TRIG_ONLY 1u
#define WCTL_TR_TRIG_WINDOW 2u

/* Register window offsets (wpu_abi.h, $C0n0-$C0nF). */
#define WCTL_REG_ID0 0x0u
#define WCTL_REG_ID1 0x1u
#define WCTL_REG_ABI 0x2u
#define WCTL_REG_TX 0x6u
#define WCTL_REG_RX 0x7u
#define WCTL_REG_RXCNT 0x8u
#define WCTL_REG_TXFREE 0x9u

/* Shared 256-byte payload scratch: module loading (streamed), the
 * streaming EXEC staging and the trace commands never run concurrently,
 * so one buffer keeps the 16-bit wpuctl image inside $BE00. */
static uint8_t wctl_scratch[WCTL_PAYLOAD_MAX];

/* --- return codes --- */
enum {
    WCTL_OK = 0,
    WCTL_E_NODEV = -1,   /* no card answered (probe) */
    WCTL_E_TIMEOUT = -2, /* polls exhausted */
    WCTL_E_BADRESP = -3, /* frame shape / CRC / magic invalid */
    WCTL_E_REJECTED = -4,/* device status != OK (see last_status) */
    WCTL_E_BADARG = -5,
    WCTL_E_IO = -6,
    WCTL_E_MISMATCH = -7 /* bench iteration result != expected */
};

/* Byte transport. put: 0 ok / -1 cannot send. get: 1 got / 0 none yet / -1 err. */
typedef struct {
    void *ctx;
    int (*put)(void *ctx, uint8_t byte);
    int (*get)(void *ctx, uint8_t *byte_out);
} wpuctl_bus_t;

typedef struct {
    wpuctl_bus_t *bus;
    uint8_t seq;
    uint8_t last_status; /* status byte of most recent response */
    uint8_t last_subcode; /* payload[0] of an error response, else 0 */
    uint8_t seen; /* transport answered at least once */
} wpuctl_t;

typedef struct {
    uint16_t board_id;
    uint16_t abi;
    uint32_t caps;
    uint16_t max_frame;
    uint16_t tx_ring;
    uint16_t rx_ring;
    uint8_t slot;
    uint8_t flags;
    uint32_t clock_khz;
} wpuctl_caps_t;

static inline uint16_t wctl_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline void wctl_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}
static inline uint32_t wctl_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wctl_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* CRC-16/CCITT-FALSE: init 0xFFFF, poly 0x1021, no reflection. */
static inline uint16_t wctl_crc16(const uint8_t *p, uint16_t n)
{
    uint16_t crc = 0xFFFFu;
    uint16_t i;
    uint8_t bit;
    for (i = 0; i < n; i++) {
        crc = (uint16_t)(crc ^ ((uint16_t)p[i] << 8));
        for (bit = 0; bit < 8; bit++)
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                                  : (uint16_t)(crc << 1);
    }
    return crc;
}

static inline void wpuctl_init(wpuctl_t *c, wpuctl_bus_t *bus)
{
    c->bus = bus;
    c->seq = 1u;
    c->last_status = 0u;
    c->last_subcode = 0u;
    c->seen = 0u;
}

/* Poll budget per received byte. Guest polls are register reads; host
 * loopback polls pump the device, so a modest budget suffices. */
#define WCTL_POLL_BUDGET 20000u

/* Read one byte, polling the transport. Returns 0 ok, E_TIMEOUT/E_IO. */
static inline int wctl_getc(wpuctl_t *c, uint8_t *out)
{
    uint32_t budget = WCTL_POLL_BUDGET;
    while (budget-- > 0u) {
        int r = c->bus->get(c->bus->ctx, out);
        if (r > 0)
            return WCTL_OK;
        if (r < 0)
            return WCTL_E_IO;
    }
    return WCTL_E_TIMEOUT;
}

/* Send one frame and receive one response frame into resp_payload.
 * On WCTL_OK the response status is checked by the caller via c->last_status;
 * a FAULT frame yields E_REJECTED with last_status = fault status. */
static inline int wctl_roundtrip(wpuctl_t *c, uint8_t type,
                                 const uint8_t *payload, uint16_t len,
                                 uint8_t *resp_type, uint8_t *resp_payload,
                                 uint16_t *resp_len)
{
    static uint8_t frame[WCTL_FRAME_MAX];
    uint8_t hdr[WCTL_HDR_LEN];
    uint8_t seq = c->seq;
    uint16_t i, total, plen;
    uint32_t budget;
    uint8_t b = 0u;
    int state;

    if (!c || !c->bus || len > WCTL_PAYLOAD_MAX)
        return WCTL_E_BADARG;
    c->seq = (uint8_t)(c->seq + 1u);
    if (c->seq == 0u)
        c->seq = 1u;

    hdr[0] = WCTL_MAGIC0;
    hdr[1] = WCTL_MAGIC1;
    hdr[2] = WCTL_WIRE_VERSION;
    hdr[3] = type;
    hdr[4] = seq;
    hdr[5] = 0u;
    wctl_wr16(hdr + 6, len);
    for (i = 0; i < WCTL_HDR_LEN; i++)
        frame[i] = hdr[i];
    for (i = 0; i < len; i++)
        frame[WCTL_HDR_LEN + i] = payload[i];
    wctl_wr16(frame + WCTL_HDR_LEN + len,
              wctl_crc16(frame, (uint16_t)(WCTL_HDR_LEN + len)));
    total = (uint16_t)(WCTL_HDR_LEN + len + WCTL_CRC_LEN);
    for (i = 0; i < total; i++) {
        if (c->bus->put(c->bus->ctx, frame[i]) != 0)
            return WCTL_E_IO;
    }

    /* Resync: skip leading garbage until 'W','P'. Bounded by total polls. */
    state = 0;
    budget = WCTL_POLL_BUDGET * 4u;
    while (state < 2) {
        int r;
        if (budget-- == 0u)
            return WCTL_E_TIMEOUT;
        r = c->bus->get(c->bus->ctx, &b);
        if (r < 0)
            return WCTL_E_IO;
        if (r == 0)
            continue;
        c->seen = 1u;
        if (state == 0)
            state = (b == WCTL_MAGIC0) ? 1 : 0;
        else
            state = (b == WCTL_MAGIC1) ? 2 : (b == WCTL_MAGIC0 ? 1 : 0);
    }
    {
        uint8_t rhdr[WCTL_HDR_LEN];
        uint8_t rcrc[WCTL_CRC_LEN];
        rhdr[0] = WCTL_MAGIC0;
        rhdr[1] = WCTL_MAGIC1;
        for (i = 2; i < WCTL_HDR_LEN; i++) {
            int rc = wctl_getc(c, &rhdr[i]);
            if (rc != WCTL_OK)
                return rc;
        }
        if (rhdr[2] != WCTL_WIRE_VERSION)
            return WCTL_E_BADRESP;
        plen = wctl_rd16(rhdr + 6);
        if (plen > WCTL_PAYLOAD_MAX)
            return WCTL_E_BADRESP;
        for (i = 0; i < plen; i++) {
            int rc = wctl_getc(c, &resp_payload[i]);
            if (rc != WCTL_OK)
                return rc;
        }
        for (i = 0; i < WCTL_CRC_LEN; i++) {
            int rc = wctl_getc(c, &rcrc[i]);
            if (rc != WCTL_OK)
                return rc;
        }
        for (i = 0; i < WCTL_HDR_LEN; i++)
            frame[i] = rhdr[i];
        for (i = 0; i < plen; i++)
            frame[WCTL_HDR_LEN + i] = resp_payload[i];
        if (wctl_rd16(rcrc) != wctl_crc16(frame, (uint16_t)(WCTL_HDR_LEN + plen)))
            return WCTL_E_BADRESP;
        if (rhdr[4] != seq)
            return WCTL_E_BADRESP;
        *resp_type = rhdr[3];
        c->last_status = rhdr[5];
        c->last_subcode = (plen >= 1u && rhdr[5] != WCTL_ST_OK) ? resp_payload[0] : 0u;
        if (resp_len)
            *resp_len = plen;
        if (rhdr[3] == WCTL_T_FAULT)
            return WCTL_E_REJECTED;
    }
    return WCTL_OK;
}

static inline int wctl_expect(wpuctl_t *c, uint8_t type,
                              const uint8_t *payload, uint16_t len,
                              uint8_t want_type, uint8_t *resp_payload,
                              uint16_t *resp_len)
{
    uint8_t rtype = 0u;
    int rc = wctl_roundtrip(c, type, payload, len, &rtype, resp_payload, resp_len);
    if (rc != WCTL_OK)
        return rc;
    if (rtype != want_type)
        return WCTL_E_BADRESP;
    if (c->last_status != WCTL_ST_OK)
        return WCTL_E_REJECTED;
    return WCTL_OK;
}

static inline int wpuctl_caps_parse(const uint8_t *p, uint16_t len,
                                    wpuctl_caps_t *out)
{
    if (!p || !out || len != WCTL_CAPS_PAYLOAD_LEN)
        return WCTL_E_BADRESP;
    out->board_id = wctl_rd16(p + WCTL_CAPS_OFF_BOARD_ID);
    out->abi = wctl_rd16(p + WCTL_CAPS_OFF_ABI);
    out->caps = wctl_rd32(p + WCTL_CAPS_OFF_CAPS);
    out->max_frame = wctl_rd16(p + WCTL_CAPS_OFF_MAX_FRAME);
    out->tx_ring = wctl_rd16(p + WCTL_CAPS_OFF_TX_RING);
    out->rx_ring = wctl_rd16(p + WCTL_CAPS_OFF_RX_RING);
    out->slot = p[WCTL_CAPS_OFF_SLOT];
    out->flags = p[WCTL_CAPS_OFF_FLAGS];
    out->clock_khz = wctl_rd32(p + WCTL_CAPS_OFF_CLOCK_KHZ);
    return WCTL_OK;
}

/* CAPS query. A silent bus (timeout, never seen) maps to E_NODEV. */
static inline int wpuctl_probe(wpuctl_t *c, wpuctl_caps_t *out)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    int rc = wctl_expect(c, WCTL_T_CAPS, NULL, 0, WCTL_T_CAPS_RSP, pl, &n);
    if (rc == WCTL_E_TIMEOUT && !c->seen)
        return WCTL_E_NODEV;
    if (rc != WCTL_OK)
        return rc;
    return wpuctl_caps_parse(pl, n, out);
}

static inline int wpuctl_ping(wpuctl_t *c)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    int rc = wctl_expect(c, WCTL_T_PING, NULL, 0, WCTL_T_PONG, pl, &n);
    if (rc == WCTL_E_TIMEOUT && !c->seen)
        return WCTL_E_NODEV;
    return rc;
}

/* Bounded chunk source: fill `dst[0..n)` with the image data at `off`.
 * The loader/exec call it with strictly increasing, contiguous offsets,
 * so implementations may stream sequentially. Returns 0 or -1. */
typedef int (*wctl_chunk_src)(void *ctx, uint16_t off, uint8_t *dst,
                              uint16_t n);

/* Bounded output sink: receives the staged output in strictly increasing
 * offsets, at most WCTL_EXEC_READ_MAX bytes per call. Returns 0 or -1. */
typedef int (*wctl_out_sink)(void *ctx, uint16_t off, const uint8_t *src,
                             uint16_t n);

static inline int wctl_mem_sink(void *ctx, uint16_t off, const uint8_t *src,
                                uint16_t n)
{
    uint8_t *out = (uint8_t *)ctx;
    uint16_t i;
    for (i = 0u; i < n; i++)
        out[off + i] = src[i];
    return 0;
}

static inline int wctl_mem_src(void *ctx, uint16_t off, uint8_t *dst,
                               uint16_t n)
{
    const uint8_t *img = (const uint8_t *)ctx;
    uint16_t i;
    for (i = 0u; i < n; i++)
        dst[i] = img[off + i];
    return 0;
}

/* Stream a wpu_mod_v1 image: BEGIN(id,total), CHUNKs, END. The image is
 * never held whole, so callers can feed a file in bounded chunks. */
static inline int wpuctl_load_from(wpuctl_t *c, uint32_t id, uint16_t total,
                                   wctl_chunk_src src, void *ctx)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    uint16_t off = 0u;
    int rc;

    if (src == NULL || total < WCTL_MOD_ID_OFF + 4u || total > WCTL_MOD_MAX)
        return WCTL_E_BADARG;
    wctl_wr32(pl, id);
    wctl_wr16(pl + 4, total);
    rc = wctl_expect(c, WCTL_BR_LOAD_BEGIN, pl, 6,
                     WCTL_BR_RSP(WCTL_BR_LOAD_BEGIN), pl, &n);
    while (rc == WCTL_OK && off < total) {
        uint16_t chunk = (uint16_t)(total - off);
        if (chunk > WCTL_CHUNK_DATA_MAX)
            chunk = WCTL_CHUNK_DATA_MAX;
        wctl_wr16(pl, off);
        if (src(ctx, off, &pl[2], chunk) != 0)
            return WCTL_E_IO;
        rc = wctl_expect(c, WCTL_BR_LOAD_CHUNK, pl, (uint16_t)(2u + chunk),
                         WCTL_BR_RSP(WCTL_BR_LOAD_CHUNK), pl, &n);
        off = (uint16_t)(off + chunk);
    }
    if (rc != WCTL_OK)
        return rc;
    return wctl_expect(c, WCTL_BR_LOAD_END, NULL, 0,
                       WCTL_BR_RSP(WCTL_BR_LOAD_END), pl, &n);
}

/* Whole image already in memory (built-ins, tests). */
static inline int wpuctl_load(wpuctl_t *c, const uint8_t *img, uint16_t len)
{
    if (!img || len < WCTL_MOD_ID_OFF + 4u || len > WCTL_MOD_MAX)
        return WCTL_E_BADARG;
    return wpuctl_load_from(c, wctl_rd32(img + WCTL_MOD_ID_OFF), len,
                            wctl_mem_src, (void *)img);
}

/* EXEC: input copied to linear memory at 0 by the bridge; result u32 and
 * out_len bytes read back from offset 0 are returned. */
static inline int wpuctl_exec(wpuctl_t *c, uint32_t id, const uint8_t *in,
                              uint16_t in_len, uint16_t out_len,
                              uint32_t *result_out, uint8_t *out,
                              uint16_t *out_got)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    uint16_t i;
    int rc;

    if (in_len > WCTL_EXEC_IN_MAX || out_len > WCTL_EXEC_OUT_MAX)
        return WCTL_E_BADARG;
    if ((in_len != 0u && !in) || (out_len != 0u && !out))
        return WCTL_E_BADARG;
    wctl_wr32(pl, id);
    wctl_wr16(pl + 4, in_len);
    wctl_wr16(pl + 6, out_len);
    for (i = 0; i < in_len; i++)
        pl[8u + i] = in[i];
    rc = wctl_expect(c, WCTL_BR_EXEC, pl, (uint16_t)(8u + in_len),
                     WCTL_BR_RSP(WCTL_BR_EXEC), pl, &n);
    if (rc != WCTL_OK)
        return rc;
    if (n < 4u || n < (uint16_t)(4u + out_len))
        return WCTL_E_BADRESP;
    if (result_out)
        *result_out = wctl_rd32(pl);
    for (i = 0; i < out_len; i++)
        out[i] = pl[4u + i];
    if (out_got)
        *out_got = out_len;
    return WCTL_OK;
}

/* --- bench (A2-1573) ------------------------------------------------------ */
#define WCTL_BENCH_DEFAULT_ITERS 16u
#define WCTL_BENCH_MAX_ITERS 4096u


/* Run exec `iters` times, verifying the result of every iteration
 * against `expected`. Stops at the first mismatch (E_MISMATCH) or
 * device error; *done_out (if non-NULL) receives completed iterations. */
static inline int wpuctl_bench(wpuctl_t *c, uint32_t id, const uint8_t *in,
                               uint16_t in_len, uint16_t iters,
                               uint32_t expected, uint16_t *done_out)
{
    uint8_t sink[4];
    uint16_t k;
    if (iters == 0u || iters > WCTL_BENCH_MAX_ITERS)
        return WCTL_E_BADARG;
    if (in_len > WCTL_EXEC_IN_MAX || (in_len != 0u && !in))
        return WCTL_E_BADARG;
    for (k = 0; k < iters; k++) {
        uint32_t result = 0u;
        uint16_t got = 0u;
        int rc = wpuctl_exec(c, id, in, in_len, 0, &result, sink, &got);
        if (rc != WCTL_OK) {
            if (done_out)
                *done_out = k;
            return rc;
        }
        if (result != expected) {
            if (done_out)
                *done_out = k;
            return WCTL_E_MISMATCH;
        }
    }
    if (done_out)
        *done_out = iters;
    return WCTL_OK;
}

/* Expected results for the built-in modules over a byte buffer. */
static inline uint32_t wpuctl_expected_sum(const uint8_t *in, uint16_t n)
{
    uint32_t s = 0u;
    uint16_t i;
    for (i = 0; i < n; i++)
        s += in[i];
    return s;
}
static inline uint32_t wpuctl_expected_xor(const uint8_t *in, uint16_t n)
{
    uint32_t x = 0u;
    uint16_t i;
    for (i = 0; i < n; i++)
        x ^= in[i];
    return x;
}

typedef struct {
    uint32_t module_id;
    uint16_t code_size;
    uint16_t exec_count;
    uint8_t flags;
    uint8_t slot;
} wpuctl_module_t;

/* Parse a LIST_MODULES response payload; strict length agreement with
 * the entry count is required (truncated/malformed -> E_BADRESP). */
static inline int wpuctl_list_parse(const uint8_t *p, uint16_t len,
                                    wpuctl_module_t *out, uint16_t cap,
                                    uint16_t *count_out, uint8_t *slots_out)
{
    uint16_t count, i;
    if (!p || len < 2u)
        return WCTL_E_BADRESP;
    count = p[1];
    if ((uint32_t)len != 2u + (uint32_t)count * WCTL_LIST_ENTRY_LEN)
        return WCTL_E_BADRESP;
    if (count > cap || (count != 0u && !out))
        return WCTL_E_BADRESP;
    if (slots_out)
        *slots_out = p[0];
    for (i = 0; i < count; i++) {
        const uint8_t *e = p + 2u + (uint32_t)i * WCTL_LIST_ENTRY_LEN;
        out[i].module_id = wctl_rd32(e + WCTL_LIST_OFF_MOD_ID);
        out[i].code_size = wctl_rd16(e + WCTL_LIST_OFF_CODE_SIZE);
        out[i].exec_count = wctl_rd16(e + WCTL_LIST_OFF_EXEC_COUNT);
        out[i].flags = e[WCTL_LIST_OFF_FLAGS];
        out[i].slot = e[WCTL_LIST_OFF_SLOT];
    }
    if (count_out)
        *count_out = count;
    return WCTL_OK;
}

static inline int wpuctl_list(wpuctl_t *c, wpuctl_module_t *out, uint16_t cap,
                              uint16_t *count_out, uint8_t *slots_out)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    int rc = wctl_expect(c, WCTL_BR_LIST_MODULES, NULL, 0,
                         WCTL_BR_RSP(WCTL_BR_LIST_MODULES), pl, &n);
    if (rc == WCTL_E_TIMEOUT && !c->seen)
        return WCTL_E_NODEV;
    if (rc != WCTL_OK)
        return rc;
    return wpuctl_list_parse(pl, n, out, cap, count_out, slots_out);
}

static inline int wpuctl_unload(wpuctl_t *c, uint32_t id)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    wctl_wr32(pl, id);
    return wctl_expect(c, WCTL_BR_UNLOAD, pl, 4, WCTL_BR_RSP(WCTL_BR_UNLOAD), pl, &n);
}

/* --- built-in reference module (A2-1572) --------------------------------
 * "sum" (alias "sum32"): result = sum of mem[0..256) via the VM's
 * REDUCE_SUM host call. The bridge zeroes linear memory past the exec
 * input, so trailing zero bytes contribute nothing and any input up to
 * the 256-byte ceiling sums correctly without a baked length. */
#define WCTL_BUILTIN_SUM_ID 0xA250u
#define WCTL_BUILTIN_XOR_ID 0xA251u
/* A2-1598: 48 hdr + 2*8 imports + 16 code; mem_ceiling 4096 so the
 * module can reduce a full staged multi-frame input (INPUT_LEN). */
#define WCTL_BUILTIN_SUM_LEN 80u
#define WCTL_BUILTIN_CODE_OFF 64u
#define WCTL_HOST_XOR_FOLD 2u
#define WCTL_CAP_XOR_FOLD (1u << 1)
#define WCTL_MOD_MAGIC 0x31555057u /* "WPU1" LE (wpu_mod.h WPU_MAGIC) */
#define WCTL_MOD_VERSION 1u
#define WCTL_MOD_HEADER_LEN 48u
#define WCTL_OP_PUSH 0x01u
#define WCTL_OP_CALL_HOST 0x14u
#define WCTL_OP_RET 0x15u
#define WCTL_HOST_REDUCE_SUM 5u
#define WCTL_CAP_REDUCE (1u << 4)

/* CRC-32 IEEE reflected (wpu_mod.h wpu_crc32). */
static inline uint32_t wctl_crc32(const uint8_t *p, uint16_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    uint16_t i;
    uint8_t bit;
    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xFFFFFFFFu;
}

static inline int wctl_name_eq(const char *a, const char *b)
{
    uint16_t i = 0u;
    if (!a || !b)
        return 0;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i])
            return 0;
        i++;
    }
    return a[i] == b[i];
}

/* Build the named built-in module image into out (cap >= WCTL_BUILTIN_SUM_LEN).
 * Returns 0 on success, -1 on unknown name / small buffer. */
static inline int wpuctl_builtin_build(const char *name, uint8_t *out,
                                       uint16_t cap, uint16_t *len_out,
                                       uint32_t *id_out)
{
    uint8_t code[16];
    uint16_t clen = 0u;
    uint16_t i;
    {
        uint32_t mid_v, host_id, capbits;
        if (!name || !out || cap < WCTL_BUILTIN_SUM_LEN)
            return -1;
        if (wctl_name_eq(name, "sum") || wctl_name_eq(name, "sum32")) {
            mid_v = WCTL_BUILTIN_SUM_ID;
            host_id = WCTL_HOST_REDUCE_SUM;
            capbits = WCTL_CAP_REDUCE;
        } else if (wctl_name_eq(name, "xor") || wctl_name_eq(name, "xor8")) {
            mid_v = WCTL_BUILTIN_XOR_ID;
            host_id = WCTL_HOST_XOR_FOLD;
            capbits = WCTL_CAP_XOR_FOLD;
        } else {
            return -1;
        }
        code[clen++] = WCTL_OP_PUSH;
        wctl_wr32(code + clen, 0u); /* addr */
        clen = (uint16_t)(clen + 4u);
        code[clen++] = WCTL_OP_CALL_HOST;
        wctl_wr32(code + clen, WCTL_HOST_INPUT_LEN); /* -> staged len */
        clen = (uint16_t)(clen + 4u);
        code[clen++] = WCTL_OP_CALL_HOST;
        wctl_wr32(code + clen, host_id);
        clen = (uint16_t)(clen + 4u);
        code[clen++] = WCTL_OP_RET;
        for (i = 0; i < WCTL_MOD_HEADER_LEN; i++)
            out[i] = 0u;
        wctl_wr32(out + 0, WCTL_MOD_MAGIC);
        wctl_wr16(out + 4, (uint16_t)WCTL_MOD_VERSION);
        wctl_wr16(out + 6, (uint16_t)WCTL_MOD_HEADER_LEN);
        wctl_wr32(out + 8, mid_v);
        wctl_wr16(out + 12, clen); /* code_len low half; high half zeroed */
        wctl_wr32(out + 16, WCTL_EXEC_STREAM_MAX); /* mem_ceiling */
        wctl_wr32(out + 20, 8u);   /* stack_ceiling */
        wctl_wr32(out + 24, 100000u); /* fuel_budget */
        wctl_wr32(out + 28, capbits | WCTL_CAP_INPUT_LEN); /* caps */
        wctl_wr32(out + 32, 0u);   /* entrypoint */
        wctl_wr32(out + 36, wctl_crc32(code, clen));
        wctl_wr32(out + 40, 2u);   /* import_count */
        wctl_wr32(out + 48, host_id);
        wctl_wr32(out + 52, capbits);
        wctl_wr32(out + 56, WCTL_HOST_INPUT_LEN);
        wctl_wr32(out + 60, WCTL_CAP_INPUT_LEN);
        for (i = 0; i < clen; i++)
            out[WCTL_BUILTIN_CODE_OFF + i] = code[i];
        if (len_out)
            *len_out = (uint16_t)(WCTL_BUILTIN_CODE_OFF + clen);
        if (id_out)
            *id_out = mid_v;
    }
    return 0;
}

/* Read a whole input file for exec -f. Returns 0 ok, -1 open/read error,
 * -2 when the file exceeds cap bytes (never silently truncates). */
static inline int wpuctl_read_input_file(const char *path, uint8_t *buf,
                                         uint16_t cap, uint16_t *len_out)
{
    int fd;
    uint16_t n = 0u;
    if (!path || !buf)
        return -1;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    while (n < cap) {
        int r = (int)read(fd, buf + n, (unsigned)(cap - n));

        if (r < 0) {
            close(fd);
            return -1;
        }
        if (r == 0)
            break;
        n = (uint16_t)(n + (uint16_t)r);
    }
    if (n == cap) {
        char c;
        int r = (int)read(fd, &c, 1);

        if (r > 0) {
            close(fd);
            return -2;
        }
    }
    close(fd);
    if (len_out)
        *len_out = n;
    return 0;
}

/* --- trace service client (WSP_SVC_TRACE, A2-1589) --------------------- */

/* (payload scratch declared once near the top of this header) */

/* --- multi-frame EXEC staging (A2-1598) ---------------------------------
 * <=248 B uses the legacy single-frame EXEC; larger inputs stage with
 * EXEC_BEGIN/CHUNK/END from a bounded source (strictly increasing
 * offsets, <=250 B per chunk, up to 4096 B). The bridge zeroes the arena
 * window at BEGIN and rejects out-of-order/oversize/truncated staging
 * with a clean state reset. */
/* Drain a staged output (out_len > WCTL_EXEC_OUT_MAX) in strictly
 * increasing offset order, feeding the sink as chunks arrive. */
static inline int wpuctl_exec_read_out(wpuctl_t *c, uint16_t out_len,
                                       wctl_out_sink sink, void *sink_ctx)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u, got = 0u;
    int rc;

    if (out_len == 0u || out_len > WCTL_EXEC_OUT_STREAM_MAX)
        return WCTL_E_BADARG;
    while (got < out_len) {
        uint32_t remain = (uint32_t)out_len - (uint32_t)got;
        uint16_t req = (remain > WCTL_EXEC_READ_MAX)
                           ? WCTL_EXEC_READ_MAX
                           : (uint16_t)remain;
        uint16_t chunk;

        wctl_wr16(pl, got);
        wctl_wr16(pl + 2, req);
        rc = wctl_expect(c, WCTL_BR_EXEC_READ, pl, 4u,
                         WCTL_BR_RSP(WCTL_BR_EXEC_READ), pl, &n);
        if (rc != WCTL_OK)
            return rc;
        if (n < 2u || wctl_rd16(pl) != got)
            return WCTL_E_BADRESP;
        chunk = (uint16_t)(n - 2u);
        if (chunk == 0u || chunk > req)
            return WCTL_E_BADRESP;
        if (sink != NULL && sink(sink_ctx, got, &pl[2], chunk) != 0)
            return WCTL_E_IO;
        got = (uint16_t)(got + chunk);
    }
    return WCTL_OK;
}

/* Buffer-backed wrapper: `out` must hold out_len bytes when non-NULL. */
static inline int wpuctl_exec_stream_from(wpuctl_t *c, uint32_t id,
                                          uint32_t in_len, uint16_t out_len,
                                          wctl_chunk_src src, void *ctx,
                                          uint32_t *result_out, uint8_t *out,
                                          uint16_t *out_got)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u, got, i;
    uint32_t off = 0u;
    int rc;

    if (src == NULL || in_len > WCTL_EXEC_STREAM_MAX ||
        out_len > WCTL_EXEC_OUT_STREAM_MAX)
        return WCTL_E_BADARG;
    wctl_wr32(pl, id);
    wctl_wr16(pl + 4, (uint16_t)in_len);
    wctl_wr16(pl + 6, out_len);
    rc = wctl_expect(c, WCTL_BR_EXEC_BEGIN, pl, 8u,
                     WCTL_BR_RSP(WCTL_BR_EXEC_BEGIN), pl, &n);
    while (rc == WCTL_OK && off < in_len) {
        uint32_t remain = in_len - off;
        uint16_t chunk = (remain > WCTL_EXEC_CHUNK_MAX)
                             ? WCTL_EXEC_CHUNK_MAX
                             : (uint16_t)remain;
        wctl_wr16(pl, (uint16_t)off);
        if (src(ctx, (uint16_t)off, &pl[2], chunk) != 0)
            return WCTL_E_IO;
        rc = wctl_expect(c, WCTL_BR_EXEC_CHUNK, pl, (uint16_t)(2u + chunk),
                         WCTL_BR_RSP(WCTL_BR_EXEC_CHUNK), pl, &n);
        if (rc == WCTL_OK)
            off += chunk;
    }
    if (rc == WCTL_OK) {
        rc = wctl_expect(c, WCTL_BR_EXEC_END, NULL, 0u,
                         WCTL_BR_RSP(WCTL_BR_EXEC_END), pl, &n);
    }
    if (rc != WCTL_OK)
        return rc;
    if (n < 4u)
        return WCTL_E_BADRESP;
    if (result_out)
        *result_out = wctl_rd32(pl);
    if (out_len <= WCTL_EXEC_OUT_MAX) {
        /* Inline response: result + the actual produced length (<= the
         * declared max; fixed modules return exactly max). */
        got = (uint16_t)(n - 4u);
        if (got > out_len)
            return WCTL_E_BADRESP;
        if (out != NULL) {
            for (i = 0u; i < got; i++)
                out[i] = pl[4u + i];
        }
        if (out_got)
            *out_got = got;
        return WCTL_OK;
    }
    /* Large output: EXEC_END returned result + the actual staged length;
     * the caller drains it with wpuctl_exec_read_out(). */
    if (n != 6u)
        return WCTL_E_BADRESP;
    got = wctl_rd16(pl + 4);
    if (got > out_len)
        return WCTL_E_BADRESP;
    if (out_got)
        *out_got = got;
    return WCTL_OK;
}

static inline int wpuctl_exec_stream_sink(wpuctl_t *c, uint32_t id,
                                          uint32_t in_len, uint16_t out_len,
                                          wctl_chunk_src src, void *ctx,
                                          uint32_t *result_out,
                                          wctl_out_sink sink, void *sink_ctx,
                                          uint16_t *out_got)
{
    uint8_t buf[WCTL_EXEC_OUT_MAX];
    uint16_t got = 0u;
    int rc;

    rc = wpuctl_exec_stream_from(c, id, in_len, out_len, src, ctx, result_out,
                                 out_len <= WCTL_EXEC_OUT_MAX ? buf : NULL,
                                 &got);
    if (rc != WCTL_OK)
        return rc;
    if (out_len <= WCTL_EXEC_OUT_MAX) {
        if (sink != NULL && out_len != 0u &&
            sink(sink_ctx, 0u, buf, out_len) != 0)
            return WCTL_E_IO;
    } else {
        rc = wpuctl_exec_read_out(c, got, sink, sink_ctx);
        if (rc != WCTL_OK)
            return rc;
    }
    if (out_got)
        *out_got = got;
    return WCTL_OK;
}

/* Memory-backed convenience wrapper (tests, built-ins). */
static inline int wpuctl_exec_stream(wpuctl_t *c, uint32_t id,
                                     const uint8_t *in, uint32_t in_len,
                                     uint16_t out_len, uint32_t *result_out,
                                     uint8_t *out, uint16_t *out_got)
{
    if (in_len > WCTL_EXEC_STREAM_MAX)
        return WCTL_E_BADARG;
    if (in_len <= WCTL_EXEC_IN_MAX)
        return wpuctl_exec(c, id, in, (uint16_t)in_len, out_len, result_out,
                           out, out_got);
    return wpuctl_exec_stream_from(c, id, in_len, out_len, wctl_mem_src,
                                   (void *)in, result_out, out, out_got);
}

typedef struct {
    uint8_t addr_filter_en; /* 0: ignore addr_lo/addr_hi */
    uint16_t addr_lo, addr_hi; /* inclusive */
    uint8_t io_mode;        /* WCTL_TR_IO_* */
    uint8_t required_mask, required_value; /* (flags & mask) == value */
    uint8_t trigger_mode;   /* WCTL_TR_TRIG_* */
    uint8_t trigger_mask, trigger_value;
    uint32_t window_events;
} wpuctl_trace_filter_t;

/* u64 wire counters are kept as lo/hi halves so 16-bit guest ints never
 * do 64-bit arithmetic; seen/filtered/captured keep the low 32 bits for
 * display (they are reset by ARM/RESET). */
typedef struct {
    uint8_t armed;
    uint8_t last_error;
    uint16_t capacity_records;
    uint16_t ring_count;
    uint16_t max_chunk_records;
    uint32_t total_lo, total_hi;
    uint32_t dropped_lo, dropped_hi;
    uint32_t triggers_lo, triggers_hi;
} wpuctl_trace_status_t;

static inline int wpuctl_trace_status_parse(const uint8_t *p, uint16_t len,
                                            wpuctl_trace_status_t *out)
{
    if (!p || !out || len != WCTL_TR_STATUS_LEN)
        return WCTL_E_BADRESP;
    out->armed = p[WCTL_TR_ST_OFF_ARMED];
    out->last_error = p[WCTL_TR_ST_OFF_LAST_ERR];
    out->capacity_records = wctl_rd16(p + WCTL_TR_ST_OFF_CAPACITY);
    out->ring_count = wctl_rd16(p + WCTL_TR_ST_OFF_COUNT);
    out->max_chunk_records = wctl_rd16(p + WCTL_TR_ST_OFF_MAX_CHUNK);
    out->total_lo = wctl_rd32(p + WCTL_TR_ST_OFF_TOTAL_CYC);
    out->total_hi = wctl_rd32(p + WCTL_TR_ST_OFF_TOTAL_CYC + 4u);
    out->dropped_lo = wctl_rd32(p + WCTL_TR_ST_OFF_DROPPED);
    out->dropped_hi = wctl_rd32(p + WCTL_TR_ST_OFF_DROPPED + 4u);
    out->triggers_lo = wctl_rd32(p + WCTL_TR_ST_OFF_TRIGGERS);
    out->triggers_hi = wctl_rd32(p + WCTL_TR_ST_OFF_TRIGGERS + 4u);
    return WCTL_OK;
}

static inline int wpuctl_trace_arm(wpuctl_t *c,
                                   const wpuctl_trace_filter_t *f)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    if (!f)
        return WCTL_E_BADARG;
    pl[WCTL_TR_ARM_OFF_ADDR_EN] = (uint8_t)(f->addr_filter_en != 0u);
    wctl_wr16(pl + WCTL_TR_ARM_OFF_ADDR_LO, f->addr_lo);
    wctl_wr16(pl + WCTL_TR_ARM_OFF_ADDR_HI, f->addr_hi);
    pl[WCTL_TR_ARM_OFF_IO_MODE] = f->io_mode;
    pl[WCTL_TR_ARM_OFF_REQ_MASK] = f->required_mask;
    pl[WCTL_TR_ARM_OFF_REQ_VALUE] = f->required_value;
    pl[WCTL_TR_ARM_OFF_TRIG_MODE] = f->trigger_mode;
    pl[WCTL_TR_ARM_OFF_TRIG_MASK] = f->trigger_mask;
    pl[WCTL_TR_ARM_OFF_TRIG_VAL] = f->trigger_value;
    wctl_wr32(pl + WCTL_TR_ARM_OFF_WINDOW, f->window_events);
    return wctl_expect(c, WCTL_TR_ARM, pl, WCTL_TR_ARM_LEN,
                       WCTL_TR_RSP(WCTL_TR_ARM), pl, &n);
}

static inline int wpuctl_trace_status(wpuctl_t *c, wpuctl_trace_status_t *out)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    int rc = wctl_expect(c, WCTL_TR_STATUS, NULL, 0,
                         WCTL_TR_RSP(WCTL_TR_STATUS), pl, &n);
    if (rc != WCTL_OK)
        return rc;
    return wpuctl_trace_status_parse(pl, n, out);
}

static inline int wpuctl_trace_reset(wpuctl_t *c)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    return wctl_expect(c, WCTL_TR_RESET, NULL, 0,
                       WCTL_TR_RSP(WCTL_TR_RESET), pl, &n);
}

/* Drain one chunk. want 1..WCTL_TR_DRAIN_MAX_RECORDS; records must hold
 * at least want*8 bytes. On success fills start/count/last and copies
 * count*8 record bytes into `records`. */
static inline int wpuctl_trace_drain_chunk(wpuctl_t *c, uint32_t start,
                                           uint8_t want, uint32_t *start_out,
                                           uint16_t *count_out,
                                           uint8_t *last_out, uint8_t *records,
                                           uint16_t rec_cap)
{
    uint8_t *pl = wctl_scratch;
    uint16_t n = 0u;
    uint16_t i;
    int rc;
    if (want == 0u || want > WCTL_TR_DRAIN_MAX_RECORDS || !records)
        return WCTL_E_BADARG;
    if ((uint16_t)want * WCTL_TR_RECORD_LEN > rec_cap)
        return WCTL_E_BADARG;
    wctl_wr32(pl, start);
    pl[4] = want;
    rc = wctl_expect(c, WCTL_TR_DRAIN, pl, WCTL_TR_DRAIN_REQ_LEN,
                     WCTL_TR_RSP(WCTL_TR_DRAIN), pl, &n);
    if (rc != WCTL_OK)
        return rc;
    if (n < WCTL_TR_DRAIN_RSP_HDR)
        return WCTL_E_BADRESP;
    {
        uint16_t count = wctl_rd16(pl + 4);
        if (count > WCTL_TR_DRAIN_MAX_RECORDS || count > want)
            return WCTL_E_BADRESP;
        if (n != (uint16_t)(WCTL_TR_DRAIN_RSP_HDR +
                            (uint32_t)count * WCTL_TR_RECORD_LEN))
            return WCTL_E_BADRESP;
        if (start_out)
            *start_out = wctl_rd32(pl);
        if (count_out)
            *count_out = count;
        if (last_out)
            *last_out = pl[6];
        for (i = 0; i < count * WCTL_TR_RECORD_LEN; i++)
            records[i] = pl[WCTL_TR_DRAIN_RSP_HDR + i];
    }
    return WCTL_OK;
}

/* Build the 48-byte a2trace_v1 file header from a TRACE_STATUS record. */
static inline void wpuctl_trace_header_build(const wpuctl_trace_status_t *st,
                                             uint8_t out[WCTL_TR_HEADER_LEN])
{
    uint16_t i;
    for (i = 0; i < WCTL_TR_HEADER_LEN; i++)
        out[i] = 0u;
    if (!st)
        return;
    wctl_wr32(out + 0, WCTL_TR_MAGIC_U32);
    wctl_wr16(out + 4, (uint16_t)WCTL_TR_FORMAT_VERSION);
    wctl_wr16(out + 6, (uint16_t)WCTL_TR_HEADER_LEN);
    wctl_wr16(out + 8, (uint16_t)WCTL_TR_RECORD_LEN);
    wctl_wr16(out + 10, 0u); /* reserved */
    wctl_wr32(out + 12, (uint32_t)st->capacity_records);
    wctl_wr32(out + 16, st->total_lo);
    wctl_wr32(out + 20, st->total_hi);
    wctl_wr32(out + 24, (uint32_t)st->ring_count);
    wctl_wr32(out + 28, 0u); /* recorded high half */
    wctl_wr32(out + 32, st->dropped_lo);
    wctl_wr32(out + 36, st->dropped_hi);
    wctl_wr32(out + 40, st->triggers_lo);
    wctl_wr32(out + 44, st->triggers_hi);
}

/* --- small pure helpers (host-tested) --- */

/* Decimal u32 parse with overflow rejection. 16-bit-int safe: all
 * arithmetic is uint32_t and the overflow test runs before multiply. */
static inline int wpuctl_parse_u32(const char *s, uint32_t *out)
{
    uint32_t v = 0u;
    if (!s || !*s || !out)
        return -1;
    for (; *s; s++) {
        uint32_t d;
        if (*s < '0' || *s > '9')
            return -1;
        d = (uint32_t)(*s - '0');
        if (v > (0xFFFFFFFFu - d) / 10u)
            return -1;
        v = v * 10u + d;
    }
    *out = v;
    return 0;
}

static inline int wctl_hexval(char ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return -1;
}

/* Decode an even-length hex string (commas/spaces ignored). */
static inline int wpuctl_hex_decode(const char *s, uint8_t *out,
                                    uint16_t cap, uint16_t *len_out)
{
    uint16_t n = 0u;
    int hi = -1;
    if (!s || !out)
        return -1;
    for (; *s; s++) {
        int v;
        if (*s == ',' || *s == ' ')
            continue;
        v = wctl_hexval(*s);
        if (v < 0)
            return -1;
        if (hi < 0) {
            hi = v;
        } else {
            if (n >= cap)
                return -1;
            out[n++] = (uint8_t)((hi << 4) | v);
            hi = -1;
        }
    }
    if (hi >= 0)
        return -1;
    if (len_out)
        *len_out = n;
    return 0;
}

/* Human name for a bridge/frame status byte; "?" when unknown. */
static inline const char *wpuctl_status_name(uint8_t st)
{
    switch (st) {
    case WCTL_ST_OK: return "ok";
    case 0x02u: return "bad-version";
    case 0x03u: return "bad-type";
    case 0x04u: return "bad-len";
    case 0x05u: return "bad-crc";
    case WCTL_BST_NO_MODULE: return "no-module";
    case 0x21u: return "bad-state";
    case 0x22u: return "bad-offset";
    case 0x23u: return "truncated";
    case WCTL_BST_VERIFY: return "verify";
    case 0x25u: return "overflow";
    case WCTL_BST_FUEL: return "fuel";
    case 0x27u: return "vm-fault";
    case 0x28u: return "bad-payload";
    case WCTL_TRST_BAD_PAYLOAD: return "trace-bad-payload";
    case WCTL_TRST_BAD_FILTER: return "trace-bad-filter";
    case WCTL_TRST_BAD_INDEX: return "trace-bad-index";
    case WCTL_TRST_BAD_CHUNK: return "trace-bad-chunk";
    default: return "?";
    }
}

#endif /* WPUCTL_CORE_H */

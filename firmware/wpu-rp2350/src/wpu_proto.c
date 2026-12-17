/* wpu_proto.c — WPU command/response state machine (clean-room).
 *
 * Properties (host-tested, also the firmware contract):
 *   - byte-at-a-time parser: no dynamic allocation, bounded stack frame
 *   - every malformed frame is answered with WPU_T_FAULT and a resync
 *   - a response that cannot fit the TX ring is dropped whole, counted,
 *     and never leaves a partial frame on the wire
 *   - after any fault, the next well-formed frame is answered normally
 */
#include <string.h>

#include "wpu_bsp.h"

static void resync(wpu_proto_t *p)
{
    p->state = (uint8_t)WPU_PS_HDR;
    p->hdr_fill = 0u;
    p->payload_fill = 0u;
    p->payload_len = 0u;
    p->crc_fill = 0u;
}

int wpu_proto_send(wpu_proto_t *p, wpu_ring_t *tx, uint8_t type,
                   uint8_t seq, uint8_t status, const uint8_t *payload,
                   uint16_t len)
{
    uint8_t frame[WPU_FRAME_MAX];
    uint16_t total;

    if (len > WPU_PAYLOAD_MAX)
        len = WPU_PAYLOAD_MAX;

    frame[WPU_OFF_MAGIC0] = WPU_MAGIC0;
    frame[WPU_OFF_MAGIC1] = WPU_MAGIC1;
    frame[WPU_OFF_VERSION] = WPU_ABI_WIRE_VERSION;
    frame[WPU_OFF_TYPE] = type;
    frame[WPU_OFF_SEQ] = seq;
    frame[WPU_OFF_STATUS] = status;
    wpu_wr16(&frame[WPU_OFF_LEN], len);
    if (len != 0u && payload != NULL)
        memcpy(&frame[WPU_HDR_LEN], payload, len);
    wpu_wr16(&frame[WPU_HDR_LEN + len], wpu_crc16(frame, (size_t)WPU_HDR_LEN + len));

    total = (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);
    if (wpu_ring_space(tx) < total) {
        p->tx_dropped++;
        p->last_status = WPU_ST_TX_DROP;
        return 0;
    }
    (void)wpu_ring_write(tx, frame, total);
    return 1;
}

static void emit_frame(wpu_proto_t *p, wpu_ring_t *tx, uint8_t type,
                       uint8_t seq, uint8_t status, const uint8_t *payload,
                       uint16_t len)
{
    (void)wpu_proto_send(p, tx, type, seq, status, payload, len);
}

static void emit_fault(wpu_proto_t *p, wpu_ring_t *tx, uint8_t status)
{
    uint8_t seq = p->hdr_fill >= 3u ? p->hdr[WPU_OFF_SEQ] : 0u;

    p->frames_bad++;
    p->last_status = status;
    emit_frame(p, tx, WPU_T_FAULT, seq, status, NULL, 0u);
    resync(p);
}

static void dispatch(wpu_proto_t *p, wpu_ring_t *tx)
{
    uint8_t type = p->hdr[WPU_OFF_TYPE];
    uint8_t seq = p->hdr[WPU_OFF_SEQ];
    uint16_t len = p->payload_len;

    p->frames_ok++;
    p->last_status = WPU_ST_OK;

    if (p->hook != NULL && type < 64u && (p->hook_mask & (1ull << type)) &&
        p->hook(p->hook_ctx, p, tx, type, seq, p->payload, len))
        return;

    switch (type) {
    case WPU_T_PING:
        emit_frame(p, tx, WPU_T_PONG, seq, WPU_ST_OK, NULL, 0u);
        break;
    case WPU_T_CAPS: {
        uint8_t payload[WPU_CAPS_PAYLOAD_LEN];
        uint8_t flags = 0u;

        (void)wpu_caps_encode(p->board, payload, &flags);
        emit_frame(p, tx, WPU_T_CAPS_RSP, seq, WPU_ST_OK, payload,
                   (uint16_t)WPU_CAPS_PAYLOAD_LEN);
        break;
    }
    case WPU_T_ECHO:
        emit_frame(p, tx, WPU_T_ECHO_RSP, seq, WPU_ST_OK, p->payload, len);
        break;
    case WPU_T_RESET:
        emit_frame(p, tx, WPU_T_ACK, seq, WPU_ST_RESET, NULL, 0u);
        wpu_proto_reset(p);
        p->last_status = WPU_ST_RESET;
        break;
    default:
        /* The header gate rejects everything else. */
        break;
    }
}

void wpu_proto_init(wpu_proto_t *p, const wpu_board_t *b)
{
    if (p == NULL)
        return;
    memset(p, 0, sizeof *p);
    p->board = b;
    resync(p);
}

void wpu_proto_reset(wpu_proto_t *p)
{
    if (p == NULL)
        return;
    resync(p);
    p->tx_seq = 0u;
    p->last_status = WPU_ST_OK;
    p->frames_ok = 0u;
    p->frames_bad = 0u;
    p->tx_dropped = 0u;
    p->garbage_bytes = 0u;
}

void wpu_proto_feed(wpu_proto_t *p, uint8_t byte, wpu_ring_t *tx)
{
    if (p == NULL || tx == NULL)
        return;

    switch (p->state) {
    case WPU_PS_HDR:
        if (p->hdr_fill == 0u) {
            if (byte != WPU_MAGIC0) {
                p->garbage_bytes++;
                return;
            }
            p->hdr[0] = byte;
            p->hdr_fill = 1u;
            return;
        }
        if (p->hdr_fill == 1u) {
            if (byte == WPU_MAGIC1) {
                p->hdr[1] = byte;
                p->hdr_fill = 2u;
                return;
            }
            /* Rescan: this byte could itself start a frame. */
            p->garbage_bytes++;
            if (byte == WPU_MAGIC0) {
                p->hdr[0] = byte;
                p->hdr_fill = 1u;
            } else {
                p->hdr_fill = 0u;
            }
            return;
        }

        p->hdr[p->hdr_fill] = byte;
        p->hdr_fill++;
        if (p->hdr_fill < WPU_HDR_LEN)
            return;

        if (p->hdr[WPU_OFF_VERSION] != WPU_ABI_WIRE_VERSION) {
            emit_fault(p, tx, WPU_ST_BAD_VERSION);
            return;
        }
        p->payload_len = wpu_rd16(&p->hdr[WPU_OFF_LEN]);
        if (p->payload_len > WPU_PAYLOAD_MAX) {
            emit_fault(p, tx, WPU_ST_BAD_LEN);
            return;
        } else {
            uint8_t t = p->hdr[WPU_OFF_TYPE];

            if ((t & WPU_T_RSP_BIT) != 0u ||
                (t != WPU_T_PING && t != WPU_T_CAPS && t != WPU_T_ECHO &&
                 t != WPU_T_RESET &&
                 !(p->hook != NULL && t < 64u &&
                   (p->hook_mask & (1ull << t))))) {
                emit_fault(p, tx, WPU_ST_BAD_TYPE);
                return;
            }
        }
        p->payload_fill = 0u;
        p->crc_fill = 0u;
        p->state = (uint8_t)(p->payload_len == 0u ? WPU_PS_CRC : WPU_PS_PAYLOAD);
        return;

    case WPU_PS_PAYLOAD:
        p->payload[p->payload_fill] = byte;
        p->payload_fill++;
        if (p->payload_fill == p->payload_len)
            p->state = (uint8_t)WPU_PS_CRC;
        return;

    case WPU_PS_CRC:
        p->crc_bytes[p->crc_fill] = byte;
        p->crc_fill++;
        if (p->crc_fill == WPU_CRC_LEN) {
            uint16_t want = wpu_rd16(p->crc_bytes);
            uint16_t got = wpu_crc16_update(
                wpu_crc16_update(0xFFFFu, p->hdr, WPU_HDR_LEN), p->payload,
                p->payload_len);

            if (want != got) {
                emit_fault(p, tx, WPU_ST_BAD_CRC);
                return;
            }
            dispatch(p, tx);
            resync(p);
            return;
        }
        return;

    default:
        resync(p);
        return;
    }
}

uint16_t wpu_proto_pump(wpu_proto_t *p, wpu_ring_t *rx, wpu_ring_t *tx,
                        uint16_t budget)
{
    uint16_t consumed = 0u;

    if (p == NULL || rx == NULL || tx == NULL)
        return 0u;

    while (consumed < budget) {
        uint8_t b;

        if (wpu_ring_read(rx, &b, 1u) != 1u)
            break;
        wpu_proto_feed(p, b, tx);
        consumed++;
    }
    return consumed;
}

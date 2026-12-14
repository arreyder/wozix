/* slip_crc.c -- SLIP-like CRC-16 framing (A2-661). Freestanding; no allocation. */
#include "slip_crc.h"

#ifndef A2_CHECKSUM_ASM          /* netd links the checksum65.s form */
uint16_t slip_crc16(const unsigned char *p, int len)
{
    uint16_t crc = 0xFFFF;
    int i;

    /* Byte fold (A2-1019): the eight CCITT steps collapsed into one
     * update, same algebra as sdk/maux/common/net.c crc16(). */
    for (i = 0; i < len; i++) {
        unsigned char x = (unsigned char)(crc >> 8) ^ p[i];
        x = (unsigned char)(x ^ (x >> 4));
        crc = (uint16_t)((crc << 8) ^ ((uint16_t)x << 12) ^
                         ((uint16_t)x << 5) ^ x);
    }
    return crc;
}
#endif

static int needs_esc(unsigned char b)
{
    return b == SLIP_FLAG || b == SLIP_ESC || b == SLIP_XON ||
           b == SLIP_XOFF || b == SLIP_CREDIT;
}

int slip_encode(unsigned char type, const unsigned char *body, int len,
                unsigned char *out, int cap)
{
    unsigned char raw[SLIP_MAX_FRAME];
    uint16_t crc;
    int rawlen, i, n = 0, need;

    if (len < 0 || len + SLIP_HDR > SLIP_MAX_FRAME || !out)
        return -1;
    raw[0] = type;
    for (i = 0; i < len; i++)
        raw[1 + i] = body[i];
    crc = slip_crc16(raw, 1 + len);
    raw[1 + len] = (unsigned char)(crc >> 8);
    raw[2 + len] = (unsigned char)crc;
    rawlen = len + SLIP_HDR;

    need = 2;                       /* the two FLAGs */
    for (i = 0; i < rawlen; i++)
        need += needs_esc(raw[i]) ? 2 : 1;
    if (need > cap)
        return -1;

    out[n++] = SLIP_FLAG;
    for (i = 0; i < rawlen; i++) {
        if (needs_esc(raw[i])) {
            out[n++] = SLIP_ESC;
            out[n++] = (unsigned char)(raw[i] ^ SLIP_ESC_XOR);
        } else {
            out[n++] = raw[i];
        }
    }
    out[n++] = SLIP_FLAG;
    return n;
}

void slip_rx_init(slip_rx *rx)
{
    rx->len = 0;
    rx->esc = 0;
    rx->overflow = 0;
    rx->plen = 0;
    rx->type = 0;
    rx->frames = rx->crc_errors = rx->oversize = rx->resyncs = 0;
}

int slip_rx_byte(slip_rx *rx, unsigned char b)
{
    if (b == SLIP_FLAG) {
        int rc = 0;
        if (rx->overflow) {
            rx->oversize++;
            rx->resyncs++;
            rc = -1;
        } else if (rx->len >= SLIP_HDR) {
            uint16_t want = (uint16_t)((uint16_t)rx->buf[rx->len - 2] << 8 |
                                       (uint16_t)rx->buf[rx->len - 1]);
            if (slip_crc16(rx->buf, rx->len - 2) == want) {
                rx->type = rx->buf[0];
                rx->plen = rx->len - SLIP_HDR;
                rx->frames++;
                rc = 1;
            } else {
                rx->crc_errors++;
                rc = -1;
            }
        } else if (rx->len > 0) {
            /* a runt: fewer than type + CRC */
            rx->resyncs++;
            rc = -1;
        } else {
            rc = 0;              /* back-to-back FLAGs: nothing to report */
        }
        rx->len = 0;
        rx->esc = 0;
        rx->overflow = 0;
        return rc;
    }
    if (rx->esc) {
        rx->esc = 0;
        b = (unsigned char)(b ^ SLIP_ESC_XOR);
        if (rx->len < SLIP_MAX_FRAME)
            rx->buf[rx->len++] = b;
        else
            rx->overflow = 1;
        return 0;
    }
    if (b == SLIP_ESC) {
        rx->esc = 1;
        return 0;
    }
    if (rx->overflow)
        return 0;                /* discard until the next FLAG */
    if (rx->len < SLIP_MAX_FRAME)
        rx->buf[rx->len++] = b;
    else
        rx->overflow = 1;
    return 0;
}

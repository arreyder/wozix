/* woz_hgr_span.h -- 65C02 dirty-span apply into Apple II HGR (A2-4249, gh#118/#99/#110).
 *
 * Wire format per span (4-byte header, payload follows immediately):
 *   byte 0: row_lo   HGR row y (0..191), u16le with byte 1
 *   byte 1: row_hi   must be 0 for y<256 (kept u16 to match A2-4243 span hdr)
 *   byte 2: byte_off column byte within the row (0..39)
 *   byte 3: len      payload bytes that follow (1..255; a span never crosses
 *                    a 40-byte row edge, so len <= 40-byte_off in practice)
 *   byte 4..: payload[len]
 * A stream is nspans spans back to back (count supplied out of band).
 *
 * Destination: row base from the 192-entry lo/hi LUT in
 * apps/common/hgrrow_lut.inc (formula of apps/common/hgrrow.inc), page
 * $2000 (page 0) or $4000 (page 1) ORed into the LUT high byte, plus
 * byte_off. Two sources, same header/dispatch:
 *   - RAM:   stream in Main RAM (Option C FLUSH_SPANS / Aux-to-Main blit).
 *   - FIFO:  stream read byte-at-a-time from a Slot-1 WPU ($C090-$C09F,
 *            A2Pico2) or Slot-6 (Open CoGS) data register straight into
 *            HGR -- no Main-RAM double buffering.
 * The implementations live in woz_hgr_span.s (ca65, 65C02). This header is
 * the C contract for producers (RP2350 core, A2-4243 Slice C1 format
 * conversion) and the host reference model in scripts/bench-dirty-spans-65c02.py.
 */
#ifndef WOZ_HGR_SPAN_H
#define WOZ_HGR_SPAN_H

#include <stddef.h>
#include <stdint.h>

#define WOZ_HGR_ROWS      192u
#define WOZ_HGR_ROW_BYTES 40u
#define WOZ_HGR_BYTES     8192u
#define WOZ_HGR_SPAN_HDR  4u   /* row u16le, byte_off u8, len u8 */
#define WOZ_HGR_SPAN_MAX  255u

/* Page-relative byte offset of (xbyte, y); same formula as hgrrow.inc. */
static inline uint32_t woz_hgr_offset(uint32_t xbyte, uint32_t y)
{
    return (y & 7u) * 1024u + ((y >> 3) & 1u) * 128u
         + ((y >> 4) & 3u) * 256u + (y >> 6) * 40u + xbyte;
}

/* Host reference: apply a RAM span stream into an 8192-byte HGR page image.
 * Returns 0 ok, -1 on malformed stream (bad row/off/len/overrun). */
static inline int woz_hgr_apply_ref(uint8_t *page8192, const uint8_t *stream,
                                    size_t stream_len, uint32_t nspans)
{
    size_t i = 0;
    uint32_t s;
    for (s = 0; s < nspans; s++) {
        uint32_t row, off, len, k;
        if (i + WOZ_HGR_SPAN_HDR > stream_len) return -1;
        row = stream[i] | ((uint32_t)stream[i + 1] << 8);
        off = stream[i + 2];
        len = stream[i + 3];
        i += WOZ_HGR_SPAN_HDR;
        if (row >= WOZ_HGR_ROWS || off >= WOZ_HGR_ROW_BYTES
            || len == 0 || off + len > WOZ_HGR_ROW_BYTES
            || i + len > stream_len)
            return -1;
        for (k = 0; k < len; k++)
            page8192[woz_hgr_offset(off + k, row)] = stream[i + k];
        i += len;
    }
    return (i == stream_len) ? 0 : -1;
}

#endif /* WOZ_HGR_SPAN_H */

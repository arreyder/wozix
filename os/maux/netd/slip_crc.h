/* slip_crc.h -- SLIP-like CRC-16 framing for the native serial link (A2-661).
 *
 * Shape (SLIP, RFC 1055): a frame is FLAG-delimited and byte-stuffed. This
 * implementation uses the *same wire discipline as the rest of the repository*
 * (internal/netgw/frame.go, internal/vio65/transport.go): FLAG $7E, ESC $7D,
 * "escape b as ESC, b^$20", escaping $7E $7D and the out-of-band controls
 * $11/$13/$16, with CRC-16/CCITT-FALSE (poly $1021, init $FFFF, no reflection)
 * over the unescaped type+body, transmitted high byte first. The bytes are
 * constants, so a link that needs literal SLIP ($C0/$DB) can change them.
 *
 * One extra byte over plain SLIP carries the packet type (RFC 1144 3.2 plus the
 * link's credit/ack): uncompressed IPv4, VJHC-compressed TCP, VJHC-uncompressed
 * TCP, or a one-byte link credit. The decoder is receiver-paced and bounded:
 * SLIP_MAX_FRAME bytes, no allocation, and it resynchronises on the next FLAG
 * after a truncated, corrupt or oversized frame.
 */
#ifndef MAUX_NETD_SLIP_CRC_H
#define MAUX_NETD_SLIP_CRC_H

#include <stdint.h>

#define SLIP_FLAG    0x7E   /* END: frame delimiter */
#define SLIP_ESC     0x7D   /* ESC */
#define SLIP_ESC_XOR 0x20
#define SLIP_XON     0x11
#define SLIP_XOFF    0x13
#define SLIP_CREDIT  0x16   /* one-byte reply credit (out of band) */

/* The frame body is a type byte, the payload, and a 2-byte CRC. */
#define SLIP_MAX_FRAME 576  /* the doc's workspace cap; includes type + CRC */
#define SLIP_HDR       3    /* type byte + 2 CRC bytes */

/* Packet-type tags (VJHC's types are reused so the bodies match). */
#define SLIP_T_CREDIT           0x01
#define SLIP_T_IPV4             VJHC_TYPE_IP               /* 0x40 */
#define SLIP_T_UNCOMPRESSED_TCP VJHC_TYPE_UNCOMPRESSED_TCP /* 0x70 */
#define SLIP_T_COMPRESSED_TCP   VJHC_TYPE_COMPRESSED_TCP   /* 0x80 */

#include "vjhc.h"

/* CRC-16/CCITT-FALSE over p[0..len). */
#if defined(__mos__) && defined(__clang__)
/* leaf: the asm form never calls back, so LLVM-MOS may keep its callers'
 * frames on the static stack. */
__attribute__((leaf))
#endif
uint16_t slip_crc16(const unsigned char *p, int len);

/* Encode one frame: FLAG, escaped(type, body, crc hi, crc lo), FLAG.
 * Returns the framed length, or -1 when it cannot fit cap or is oversized. */
int slip_encode(unsigned char type, const unsigned char *body, int len,
                unsigned char *out, int cap);

/* Streaming receiver. Feed bytes in arrival order. */
typedef struct {
    unsigned char buf[SLIP_MAX_FRAME];  /* unescaped type+body+crc */
    int len;
    int esc;
    int overflow;
    int plen;                           /* payload length of the last frame */
    unsigned char type;                 /* valid after a completed frame */
    unsigned long frames, crc_errors, oversize, resyncs;
} slip_rx;

void slip_rx_init(slip_rx *rx);

/* Feed one byte. Returns:
 *   1  a good frame completed: rx->type and rx->buf[1..rx->len-3) is the payload
 *   0  more bytes are needed
 *  -1  the FLAG closed a bad frame (CRC mismatch, too short, or oversized);
 *      it was dropped and the receiver is ready for the next one
 * The caller must call vjhc_link_error() on the decompressor for -1. */
int slip_rx_byte(slip_rx *rx, unsigned char b);

/* Payload of the last completed frame (after the type byte). */
static inline const unsigned char *slip_rx_payload(const slip_rx *rx)
{
    return rx->buf + 1;
}
static inline int slip_rx_payload_len(const slip_rx *rx)
{
    return rx->plen;             /* captured when the frame completed */
}

#endif /* MAUX_NETD_SLIP_CRC_H */

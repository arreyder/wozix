/* vjhc.h -- RFC 1144 Van Jacobson TCP/IP header compression (A2-661).
 *
 * Freestanding, 65C02-clean C: only <stdint.h>, no allocation, no syscalls.
 * It is a line-by-line port of the Go oracle in internal/vjhc/vjhc.go, so the
 * two agree byte-for-byte on every packet (proved by
 * internal/vjhc/differential_c_test.go).
 *
 * Packet types on the link (RFC 1144 3.2): TypeIP (unchanged), TypeUncompressed
 * TCP (full header, the IP protocol byte carries the slot number, refreshes the
 * decompressor's state) and TypeCompressedTCP (change mask, optional slot, TCP
 * checksum, deltas, then data).
 *
 * State: one slot per direction of each connection. VJHC_SLOTS slots of
 * VJHC_HDR_MAX bytes fit in well under 1 KiB of BSS.
 */
#ifndef MAUX_NETD_VJHC_H
#define MAUX_NETD_VJHC_H

#include <stdint.h>

#define VJHC_TYPE_IP              0x40
#define VJHC_TYPE_UNCOMPRESSED_TCP 0x70
#define VJHC_TYPE_COMPRESSED_TCP  0x80

#define VJHC_SLOTS   16      /* RFC 1144 allows up to 256; 16 is the reference */
#define VJHC_HDR_MAX 128     /* 60-byte IP + 60-byte TCP headers, with room */

/* Change-mask bits (RFC 1144). newC carries "a slot byte follows". */
#define VJHC_NEW_C 0x40
#define VJHC_NEW_I 0x20
#define VJHC_NEW_P 0x10
#define VJHC_NEW_S 0x08
#define VJHC_NEW_A 0x04
#define VJHC_NEW_W 0x02
#define VJHC_NEW_U 0x01

#define VJHC_SPECIAL_I    (VJHC_NEW_S | VJHC_NEW_W | VJHC_NEW_U)   /* echoed interactive */
#define VJHC_SPECIAL_D    (VJHC_NEW_S | VJHC_NEW_A | VJHC_NEW_W | VJHC_NEW_U)
#define VJHC_SPECIAL_MASK (VJHC_NEW_S | VJHC_NEW_A | VJHC_NEW_W | VJHC_NEW_U)

/* Return codes for vjhc_decompress: bytes >= 0, or one of these. Both set the
 * decompressor's toss flag, exactly like the Go LinkError/timeout paths. */
#define VJHC_ERR_BAD  (-1)   /* discarded and left tossing */
#define VJHC_ERR_TOSS (-2)   /* already tossing until an uncompressed packet */

typedef struct {
    unsigned char hdr[VJHC_HDR_MAX];
    unsigned char hdrlen;
    unsigned char valid;
} vjhc_slot;

typedef struct {
    vjhc_slot slots[VJHC_SLOTS];
    int last_sent;
    int slot_ids;      /* always send the slot number (the C bit) */
} vjhc_comp;

typedef struct {
    vjhc_slot slots[VJHC_SLOTS];
    int last;
    int toss;
} vjhc_decomp;

/* RFC 1071 one's-complement checksum over len bytes (also used for ICMP/UDP). */
uint16_t ip_checksum(const unsigned char *p, int len);

void vjhc_comp_init(vjhc_comp *c);
void vjhc_decomp_init(vjhc_decomp *d);

/* Compress one IPv4 datagram. Sets *type to VJHC_TYPE_IP (and copies p) when
 * the packet cannot be compressed. Returns the bytes written to out (>= 0),
 * or -1 when out is too small. */
int vjhc_compress(vjhc_comp *c, const unsigned char *p, int len,
                  unsigned char *type, unsigned char *out, int cap);

/* Tell the decompressor a frame was lost or damaged. */
void vjhc_link_error(vjhc_decomp *d);

/* Rebuild the IPv4 datagram from a link packet. Returns the bytes written to
 * out, VJHC_ERR_BAD or VJHC_ERR_TOSS; -3 when out is too small. */
int vjhc_decompress(vjhc_decomp *d, unsigned char type, const unsigned char *b,
                    int len, unsigned char *out, int cap);

#endif /* MAUX_NETD_VJHC_H */

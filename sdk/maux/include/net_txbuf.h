/* net_txbuf.h -- opt-in TX write coalescing for the maux networking SDK.
 *
 * A caller-owned buffer that batches many small net_write() calls into full
 * NET_MAX_PAYLOAD-byte frames. Apps that never include this header pay 0 B:
 * the code lives in its own object (net_txbuf.o) in maux.lib / libmaux.a, and
 * the linker pulls it in only when a symbol is referenced. Zero kernel bytes;
 * net_write() itself is unchanged, and strict window = 1 pacing is preserved
 * because every chunk goes out through the same net_write() once full.
 */
#ifndef MAUX_NET_TXBUF_H
#define MAUX_NET_TXBUF_H

/* Matches the gateway frame payload (internal/netgw MaxPayload = 192 and
 * net.c's own MAX_PAYLOAD). Larger caps are clamped to this. */
#define NET_MAX_PAYLOAD 192

struct net_txbuf {
    int handle;                 /* opaque connection id (informational) */
    unsigned char *buf;         /* caller-owned storage, cap bytes */
    unsigned int cap;           /* 1..NET_MAX_PAYLOAD */
    unsigned int len;           /* bytes currently buffered */
};

/* Bind a caller buffer (cap >= 1, clamped to NET_MAX_PAYLOAD). Returns 0/-1. */
int net_txbuf_init(struct net_txbuf *b, int handle, unsigned char *buf, unsigned int cap);

/* Coalesce data; full cap-byte chunks flush via net_write() as they fill, the
 * tail stays buffered. Returns 0, or -1 on error (buffer left consistent). */
int net_txbuf_write(struct net_txbuf *b, const void *data, unsigned int len);

int net_txbuf_putc(struct net_txbuf *b, unsigned char c);
int net_txbuf_puts(struct net_txbuf *b, const char *s);

/* Flush any pending bytes. Returns 0 (including the empty no-op), or -1 on
 * error; handles short net_write() returns by looping until drained. */
int net_txbuf_flush(struct net_txbuf *b);

#endif /* MAUX_NET_TXBUF_H */

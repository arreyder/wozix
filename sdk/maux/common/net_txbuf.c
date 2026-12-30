/* net_txbuf.c -- opt-in TX write coalescing (see net_txbuf.h).
 *
 * Every byte still leaves through net_write(); only the CALL COUNT drops. A
 * short (positive) net_write() return is retried until the chunk is drained;
 * a 0 (output full) or < 0 stops with the undrained bytes preserved at the
 * front of the buffer, so no byte is ever lost.
 */
#include <string.h>

#include <net.h>
#include <net_txbuf.h>

/* Flush the first n bytes of the buffer, compacting it. Returns 0 when all n
 * are out, else -1 (undrained bytes kept at buf[0..len)). */
static int drain_front(struct net_txbuf *b, unsigned int n)
{
    unsigned int off = 0;
    while (off < n) {
        int r = net_write(b->buf + off, n - off);
        if (r <= 0)
            break;              /* 0 = full, <0 = error: no progress */
        off += (unsigned int)r;
    }
    if (off >= b->len) {
        b->len = 0;
    } else if (off > 0) {
        memmove(b->buf, b->buf + off, b->len - off);
        b->len -= off;
    }
    return off == n ? 0 : -1;
}

int net_txbuf_init(struct net_txbuf *b, int handle, unsigned char *buf, unsigned int cap)
{
    if (!b || !buf || cap == 0)
        return -1;
    if (cap > NET_MAX_PAYLOAD)
        cap = NET_MAX_PAYLOAD;
    b->handle = handle;
    b->buf = buf;
    b->cap = cap;
    b->len = 0;
    return 0;
}

int net_txbuf_write(struct net_txbuf *b, const void *data, unsigned int len)
{
    const unsigned char *p = (const unsigned char *)data;

    if (!b || !b->buf || (!data && len))
        return -1;
    while (len > 0) {
        unsigned int room = b->cap - b->len;
        unsigned int n;
        if (room == 0) {                    /* shouldn't happen (flushed below) */
            if (drain_front(b, b->len) < 0)
                return -1;
            continue;
        }
        n = len < room ? len : room;
        memcpy(b->buf + b->len, p, n);
        b->len += n;
        p += n;
        len -= n;
        if (b->len == b->cap && drain_front(b, b->len) < 0)
            return -1;
    }
    return 0;
}

int net_txbuf_putc(struct net_txbuf *b, unsigned char c)
{
    return net_txbuf_write(b, &c, 1);
}

int net_txbuf_puts(struct net_txbuf *b, const char *s)
{
    return net_txbuf_write(b, s, (unsigned int)strlen(s));
}

int net_txbuf_flush(struct net_txbuf *b)
{
    if (!b || !b->buf)
        return -1;
    if (b->len == 0)
        return 0;                           /* zero-call no-op */
    return drain_front(b, b->len);
}

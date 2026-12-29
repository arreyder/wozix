/* A2-1384: the owned asynchronous A2CoGS FIFO state machine (cogs.h).
 *
 * Transport-agnostic, pure C, no syscall: the same object file is linked into
 * libmaux.a for the 65C02 and compiled by gcc in scripts/test-cogs-async.py,
 * so every transition below is covered on the host before it ever runs on a
 * card. The port layer (cogs_port.c) supplies framing I/O and the lease.
 *
 * Rules this file enforces, in one place:
 *   - one session owns the FIFOs; a second open is EBUSY;
 *   - one transaction in flight; a second submit is EBUSY;
 *   - a raw write while a transaction is in flight is EBUSY (the single-FIFO
 *     owner rule that keeps a stray cogsctl from eating an async reply);
 *   - DATA (0x91) events never end a transaction: they are the stream;
 *   - the transaction ends on want_op (HTTP_DONE 0x95, or any reply opcode),
 *     on ERROR (0x93), or on its deadline -- each exactly once;
 *   - events that belong to nobody are counted, not dropped silently. */
#include <errno.h>
#include <string.h>

#include <cogs.h>
#ifdef COGS_LC
/* A2-1397: a flat-constrained caller (httpget) links LC copies of this
 * engine (.lc.text at $D000, link-lc.ld) because its flat region cannot
 * hold it; noinline keeps LTO from copying an LC body into a flat caller.
 * The plain build into libmaux.a is unchanged. */
#pragma clang attribute push(__attribute__((section(".lc.text"), noinline)), apply_to = function)
#endif

#define AQ_SOCK_NONE 0xFF

/* Request payload[0] is the socket for the socket-scoped commands. */
static unsigned char aq_frame_sock(const unsigned char *frame, unsigned flen)
{
    if (flen < 4)
        return AQ_SOCK_NONE;
    switch (frame[0]) {
    case 0x10:                          /* CONNECT */
    case 0x11:                          /* SEND */
    case 0x12:                          /* CLOSE */
    case 0x20:                          /* HTTP */
    case 0x32:                          /* JSON_GET */
        return frame[3] <= 3 ? frame[3] : AQ_SOCK_NONE;
    }
    return AQ_SOCK_NONE;
}

static int aq_event_foreign(unsigned char op, unsigned char sock,
                            unsigned char tx_sock)
{
    if (sock == tx_sock)
        return 0;
    switch (op) {
    case COGS_AQ_DATA:
    case COGS_AQ_HTTP_DONE:
    case 0x90:                          /* CONNECTED */
    case 0x92:                          /* CLOSED */
    case 0x9A:                          /* SEND_ACK */
        return 1;
    case COGS_AQ_ERROR:
        return sock != 0xFF;            /* $FF is command-scoped for us */
    }
    return 0;
}

static unsigned long aq_ms_to_ticks(unsigned long ms)
{
    if (ms > 0x7FFFFFFFUL)
        ms = 0x7FFFFFFFUL;
    return (ms + 16UL) / 17UL;
}

/* 0 timeout_ms means "no deadline". */
static void clear_session(struct cogs_aq *aq)
{
    aq->pend_op = 0;
    aq->want_op = 0;
    aq->last_op = 0;
    aq->card_err = 0;
    aq->last_err = 0;
    aq->matches = 0;
    aq->skipped = 0;
    aq->tx_sock = AQ_SOCK_NONE;
    aq->timed = 0;
    aq->rx_partial = 0;
    aq->deadline = 0;
}

int cogs_aq_open(struct cogs_aq *aq, const struct cogs_aq_xport *x, void *ctx)
{
    if (!aq) {
        errno = EINVAL;
        return -1;
    }
    if (aq->state >= COGS_AQ_IDLE && aq->state <= COGS_AQ_QUARANTINED) {
        /* this struct already owns a session (garbage high bytes are an
         * uninitialized caller, treated as CLOSED) */
        errno = EBUSY;
        return -1;
    }
    if (!x || !x->acquire || !x->release || !x->send || !x->recv || !x->now) {
        errno = EINVAL;
        return -1;
    }
    aq->x = x;
    aq->ctx = ctx;
    clear_session(aq);
    if (x->acquire(ctx) != 0)
        return -1;                      /* the transport's errno: EBUSY/ENODEV */
    aq->state = COGS_AQ_IDLE;
    return 0;
}

int cogs_aq_submit(struct cogs_aq *aq, unsigned char op, unsigned char want_op,
                   const void *payload, unsigned len, unsigned timeout_ms)
{
    if (!aq || aq->state == COGS_AQ_CLOSED) {
        errno = EBADF;
        return -1;
    }
    if (aq->state == COGS_AQ_QUARANTINED) {
        errno = EIO;
        return -1;
    }
    if (aq->state == COGS_AQ_BUSY) {     /* one transaction at a time */
        errno = EBUSY;
        return -1;
    }
    if (aq->rx_partial) {                /* resumable RX owns buf */
        errno = EBUSY;
        return -1;
    }
    if (len > COGS_AQ_FRAME_MAX - 3u || (len && !payload)) {
        errno = EINVAL;
        return -1;
    }
    aq->buf[0] = op;
    aq->buf[1] = (unsigned char)len;
    aq->buf[2] = (unsigned char)(len >> 8);
    if (len)
        memcpy(aq->buf + 3, payload, len);
    return cogs_aq_submit_frame(aq, want_op, aq->buf, 3 + len, timeout_ms);
}

int cogs_aq_submit_frame(struct cogs_aq *aq, unsigned char want_op,
                         const unsigned char *frame, unsigned flen,
                         unsigned timeout_ms)
{
    if (!aq || aq->state == COGS_AQ_CLOSED) {
        errno = EBADF;
        return -1;
    }
    if (aq->state == COGS_AQ_QUARANTINED) {
        errno = EIO;
        return -1;
    }
    if (aq->state == COGS_AQ_BUSY) {
        errno = EBUSY;
        return -1;
    }
    if (aq->rx_partial) {
        errno = EBUSY;
        return -1;
    }
    if (!frame || flen < 3u || flen - 3u > COGS_TX_PAYLOAD_MAX ||
        (unsigned)(frame[1] | (frame[2] << 8)) != flen - 3u) {
        errno = EINVAL;
        return -1;
    }
    {
        unsigned long now = 0, ticks = 0;
        if (timeout_ms) {
            ticks = aq_ms_to_ticks(timeout_ms);
            now = aq->x->now(aq->ctx);
            if (now == COGS_AQ_CLOCK_BAD) {
                aq->last_err = (unsigned char)EIO;
                aq->state = COGS_AQ_FAILED;
                aq->tx_sock = AQ_SOCK_NONE;
                aq->timed = 0;
                aq->deadline = 0;
                errno = EIO;
                return -1;
            }
        }
        if (aq->x->send(aq->ctx, frame, flen) != 0) {
            aq->last_err = (unsigned char)errno;
            aq->state = COGS_AQ_FAILED;
            aq->tx_sock = AQ_SOCK_NONE;
            aq->timed = 0;
            aq->deadline = 0;
            return -1;
        }
        aq->pend_op = frame[0];
        aq->want_op = want_op;
        aq->card_err = 0;
        aq->tx_sock = aq_frame_sock(frame, flen);
        aq->state = COGS_AQ_BUSY;
        aq->timed = timeout_ms ? 1 : 0;
        aq->deadline = timeout_ms
            ? (unsigned long)(uint32_t)((uint32_t)now + (uint32_t)ticks)
            : 0;
    }
    return 0;
}

int cogs_aq_poll(struct cogs_aq *aq, struct cogs_aq_event *ev)
{
    unsigned len = 0;
    unsigned char op = 0;
    int r;

    if (!aq || !ev || aq->state == COGS_AQ_CLOSED) {
        errno = EBADF;
        return -1;
    }
    if (aq->state == COGS_AQ_QUARANTINED) {
        errno = EIO;
        return -1;
    }
    /* A deadline first: the caller must learn about it even if the FIFO is
     * now holding an unrelated event. Signed difference, so a 32-bit tick
     * wrap does not turn into an early timeout. */
    if (aq->state == COGS_AQ_BUSY && aq->timed) {
        unsigned long now = aq->x->now(aq->ctx);
        if (now == COGS_AQ_CLOCK_BAD) {
            aq->last_err = (unsigned char)EIO;
            aq->state = COGS_AQ_QUARANTINED;
            aq->card_err = 0;
            aq->tx_sock = AQ_SOCK_NONE;
            aq->timed = 0;
            aq->deadline = 0;
            errno = EIO;
            return -1;
        }
        if ((int32_t)((uint32_t)now - (uint32_t)aq->deadline) >= 0) {
            aq->state = COGS_AQ_QUARANTINED;
            aq->last_op = COGS_AQ_TIMEOUT;
            aq->last_err = (unsigned char)ETIMEDOUT;
            aq->card_err = 0;
            aq->tx_sock = AQ_SOCK_NONE;
            aq->timed = 0;
            aq->deadline = 0;
            ev->kind = COGS_AQ_TIMEOUT;
            ev->card_err = 0;
            ev->len = 0;
            return 1;
        }
    }
    r = aq->x->recv(aq->ctx, aq->buf, COGS_AQ_FRAME_MAX, &len, &op);
    if (r < 0) {
        aq->last_err = (unsigned char)errno;
        aq->state = COGS_AQ_QUARANTINED;
        aq->card_err = 0;
        aq->tx_sock = AQ_SOCK_NONE;
        aq->timed = 0;
        aq->deadline = 0;
        return -1;
    }
    if (r == 0) {
        aq->rx_partial = (unsigned char)(len != 0);
        return 0;                       /* bounded, non-blocking: nothing yet */
    }
    aq->rx_partial = 0;
    if (len > COGS_AQ_FRAME_MAX) {
        aq->last_err = (unsigned char)EMSGSIZE;
        aq->state = COGS_AQ_FAILED;
        aq->card_err = 0;
        aq->tx_sock = AQ_SOCK_NONE;
        aq->timed = 0;
        aq->deadline = 0;
        errno = EMSGSIZE;
        return -1;
    }
    if (aq->tx_sock != AQ_SOCK_NONE && len >= 1 &&
        aq_event_foreign(op, aq->buf[0], aq->tx_sock)) {
        ++aq->skipped;                  /* foreign socket reply: consumed */
        return 0;
    }
    ev->kind = op;
    ev->len = (unsigned short)len;
    ev->card_err = 0;
    aq->last_op = op;
    if (op == COGS_AQ_ERROR) {
        /* payload is socket, code (cogs-abi.md: an ERROR with socket $FF is
         * the card refusing the command outright). */
        ev->card_err = (unsigned char)(len >= 2 ? aq->buf[1]
                                              : (len ? aq->buf[0] : 0));
        aq->card_err = ev->card_err;
        aq->state = COGS_AQ_FAILED;
        aq->tx_sock = AQ_SOCK_NONE;
        aq->timed = 0;
        aq->deadline = 0;
        return 1;
    }
    if (op == COGS_AQ_DATA)
        return 1;                       /* the stream, not the end of it */
    if (aq->state == COGS_AQ_BUSY && op == aq->want_op) {
        aq->state = COGS_AQ_DONE;
        aq->tx_sock = AQ_SOCK_NONE;
        aq->timed = 0;
        aq->deadline = 0;
        ++aq->matches;
    } else {
        ++aq->skipped;                  /* somebody else's event: reported */
    }
    return 1;
}

int cogs_aq_write(struct cogs_aq *aq, const void *frame, unsigned len)
{
    if (!aq || aq->state == COGS_AQ_CLOSED) {
        errno = EBADF;
        return -1;
    }
    if (aq->state == COGS_AQ_QUARANTINED) {
        errno = EIO;
        return -1;
    }
    if (aq->state == COGS_AQ_BUSY) {    /* the single-FIFO owner rule */
        errno = EBUSY;
        return -1;
    }
    if (aq->rx_partial) {
        errno = EBUSY;
        return -1;
    }
    if (!frame || len < 3) {
        errno = EINVAL;
        return -1;
    }
    if (aq->x->send(aq->ctx, (const unsigned char *)frame, len) != 0) {
        aq->last_err = (unsigned char)errno;
        return -1;
    }
    return 0;
}

void cogs_aq_close(struct cogs_aq *aq)
{
    if (!aq || aq->state == COGS_AQ_CLOSED)
        return;
    if (aq->x && aq->x->release)
        aq->x->release(aq->ctx);
    aq->state = COGS_AQ_CLOSED;
    clear_session(aq);
}

int cogs_aq_reset(struct cogs_aq *aq)
{
    if (!aq || aq->state == COGS_AQ_CLOSED) {
        errno = EBADF;
        return -1;
    }
    if (aq->x && aq->x->release)
        aq->x->release(aq->ctx);
    clear_session(aq);
    aq->state = COGS_AQ_CLOSED;
    if (!aq->x || aq->x->acquire(aq->ctx) != 0)
        return -1;
    aq->state = COGS_AQ_IDLE;
    return 0;
}

/* A2-1390 Phase C: HASH ($30) one-shot framing (see cogs.h). */

int cogs_aq_hash_build(const unsigned char *data, unsigned len,
                       unsigned char *buf, unsigned cap)
{
    if (len > COGS_HASH_MAX || cap < 3u + len || (len && !data) || !buf)
        return -1;
    buf[0] = 0;                                 /* 0: SHA-256 */
    buf[1] = (unsigned char)len;
    buf[2] = (unsigned char)(len >> 8);
    if (len)
        memcpy(buf + 3, data, len);
    return (int)(3u + len);
}

int cogs_aq_hash_digest(const unsigned char *p, unsigned len,
                        unsigned char *out)
{
    if (!p || !out || len < COGS_HASH_DIGEST)
        return -1;
    memcpy(out, p, COGS_HASH_DIGEST);
    return 0;
}

int cogs_aq_hash_worthwhile(int hw_has_cogs, unsigned len)
{
    return hw_has_cogs && len <= COGS_HASH_MAX && len <= COGS_HASH_AQ_MAX;
}

/* The staging frame is file scope, not a local: cc65's soft stack cannot
 * hold the card's 2,048-byte maximum (and rejects the frame size as "too
 * many local variables"). The service is single-owner by contract, so one
 * scratch frame is enough. */
static unsigned char hash_req[COGS_HASH_HDR + COGS_HASH_MAX];

int cogs_aq_hash_once(struct cogs_aq *aq, const unsigned char *data,
                      unsigned len, unsigned char *md, unsigned deadline_ms,
                      void (*idle)(void))
{
    if (!aq || !md || len > COGS_HASH_MAX || (len && !data)) {
        if (aq)
            cogs_aq_close(aq);
        return -1;
    }
    if (len)
        memcpy(hash_req + COGS_HASH_HDR, data, len);
    return cogs_aq_hash_frame(aq, hash_req, len, md, deadline_ms, idle);
}

int cogs_aq_hash_frame(struct cogs_aq *aq, unsigned char *frame,
                       unsigned len, unsigned char *md, unsigned deadline_ms,
                       void (*idle)(void))
{
    struct cogs_aq_event ev;
    int r;
    unsigned plen = 3u + len;

    if (!aq || !md)
        return -1;
    if (!frame || len > COGS_HASH_MAX) {
        cogs_aq_close(aq);
        return -1;
    }
    frame[0] = COGS_HASH_OP;
    frame[1] = (unsigned char)plen;
    frame[2] = (unsigned char)(plen >> 8);
    frame[3] = 0;                       /* algo 0: SHA-256 */
    frame[4] = (unsigned char)len;
    frame[5] = (unsigned char)(len >> 8);
    if (cogs_aq_submit_frame(aq, COGS_HASH_REPLY, frame, 3u + plen,
                             deadline_ms) != 0) {
        cogs_aq_close(aq);
        return -1;
    }
    for (;;) {
        r = cogs_aq_poll(aq, &ev);
        if (r < 0)
            break;
        if (r == 0) {
            if (idle)
                idle();
            continue;
        }
        if (ev.kind == COGS_HASH_REPLY) {
            if (cogs_aq_hash_digest(cogs_aq_payload(aq), ev.len, md) == 0) {
                cogs_aq_close(aq);
                return 0;
            }
            break;          /* a short $B0 reply is terminal: fall back */
        }
        if (ev.kind == COGS_AQ_ERROR || ev.kind == COGS_AQ_TIMEOUT)
            break;
    }
    cogs_aq_close(aq);
    return -1;
}

/* A2-1397 Phase C: RESOLVE ($0B) and RANDOM ($31) framing (see cogs.h). */

int cogs_aq_resolve_build(const char *name, unsigned char *buf, unsigned cap)
{
    unsigned n = 0;

    if (!name || !buf)
        goto bad;
    n = (unsigned)strlen(name);
    if (n == 0 || n > COGS_RESOLVE_NAME_MAX || cap < n)
        goto bad;
    memcpy(buf, name, n);
    return (int)n;
bad:
    errno = EINVAL;
    return -1;
}

int cogs_aq_resolve_parse(const unsigned char *p, unsigned len,
                          unsigned char (*addrs)[4], int max)
{
    unsigned naddr, i;

    if (!p || len < 2 || max < 0) {
        errno = EIO;
        return -1;
    }
    if (p[0] != 0) {                    /* 1 NOT_JOINED, 2 DNS_FAIL */
        errno = p[0] == 1 ? EHOSTUNREACH : ENOENT;
        return -1;
    }
    naddr = p[1];
    if (naddr > 4 || 2u + naddr * 4u > len || (int)naddr > max) {
        errno = EIO;
        return -1;
    }
    for (i = 0; i < naddr; i++)
        memcpy(addrs[i], p + 2 + i * 4, 4);
    return (int)naddr;
}

int cogs_aq_resolve_worthwhile(int hw_has_cogs)
{
    return hw_has_cogs != 0;
}

/* cc65 cannot put the 256-byte name buffer on the soft stack; the service
 * is single-owner, so one file-scope staging name is enough. */
static unsigned char resolve_req[COGS_RESOLVE_NAME_MAX + 1];

int cogs_aq_resolve_once(struct cogs_aq *aq, const char *host, uint32_t *out,
                         unsigned deadline_ms, void (*idle)(void))
{
    unsigned char addrs[4][4];
    struct cogs_aq_event ev;
    int rlen;

    if (!aq || !out)
        return -1;
    rlen = cogs_aq_resolve_build(host, resolve_req, sizeof resolve_req);
    if (rlen < 0 ||
        cogs_aq_submit(aq, COGS_RESOLVE_OP, COGS_RESOLVE_REPLY, resolve_req,
                       (unsigned)rlen, deadline_ms) != 0) {
        cogs_aq_close(aq);
        return -1;
    }
    for (;;) {
        int r = cogs_aq_poll(aq, &ev);

        if (r < 0)
            break;
        if (r == 0) {
            if (idle)
                idle();
            continue;
        }
        if (ev.kind == COGS_AQ_ERROR) {
            errno = EHOSTUNREACH;
            break;
        }
        if (ev.kind == COGS_AQ_TIMEOUT) {
            errno = ETIMEDOUT;
            break;
        }
        if (ev.kind == COGS_RESOLVE_REPLY) {
            int n = cogs_aq_resolve_parse(cogs_aq_payload(aq), ev.len,
                                          addrs, 4);
            if (n > 0) {
                const unsigned char *b = addrs[0];
                *out = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
                       ((uint32_t)b[2] << 8) | (uint32_t)b[3];
                cogs_aq_close(aq);
                return 0;
            }
            errno = ENOENT;
            break;
        }
    }
    cogs_aq_close(aq);
    return -1;
}

int cogs_aq_random_build(unsigned count, unsigned char *buf, unsigned cap)
{
    if (!buf || cap < 1 || count == 0 || count > COGS_RANDOM_MAX) {
        errno = EINVAL;
        return -1;
    }
    buf[0] = (unsigned char)count;
    return 1;
}

int cogs_aq_random_parse(const unsigned char *p, unsigned len,
                         unsigned char *out, unsigned want)
{
    if (!out || len < want || (want && !p)) {
        errno = EIO;
        return -1;
    }
    if (want)
        memcpy(out, p, want);
    return 0;
}

int cogs_aq_random_worthwhile(int hw_has_cogs, unsigned len)
{
    return hw_has_cogs && len != 0;
}

/* A2-1426: TIME ($05) / PREFS ($06) / LOCALTIME ($0F) framing (see cogs.h).
 * The parsers mirror apps/maux/cogs_time.h's pure payload logic so the one
 * shared helper and timesync's host fixture pin the same epoch math:
 * LOCALTIME counts seconds since 1904-01-01 (COGS_EPOCH_1904 =
 * 2082844800), never the RFC 868 1900 epoch (2208988800). */

static unsigned long aq_le32(const unsigned char *p)
{
    return ((unsigned long)p[0]) | ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

int cogs_aq_time_parse(const unsigned char *p, unsigned len,
                       unsigned long *out)
{
    unsigned long u;

    if (!p || !out || len < 4u) {
        errno = EIO;
        return -1;
    }
    u = aq_le32(p);
    if (u == 0 || u > COGS_UNIX_MAX) {
        errno = EIO;
        return -1;
    }
    *out = u;
    return 0;
}

int cogs_aq_prefs_tz_parse(const unsigned char *p, unsigned len,
                           int *tz_minutes)
{
    int v;

    if (!p || !tz_minutes || len < 5u || p[0] != 0) {
        errno = EIO;
        return -1;
    }
    v = (int)p[3] | ((int)p[4] << 8);
    if (v & 0x8000)
        v -= 0x10000;
    if (v < -16 * 60 || v > 16 * 60) {
        errno = EIO;
        return -1;                     /* garbled offset: reject, do not set */
    }
    *tz_minutes = v;
    return 0;
}

int cogs_aq_localtime_parse(const unsigned char *p, unsigned len,
                            int tz_minutes, unsigned long *out)
{
    unsigned long secs, base, u;
    long off;

    if (!p || !out || len < 6u || p[0] == 0) {
        errno = EIO;
        return -1;                     /* no wall clock yet: do not write */
    }
    secs = aq_le32(p + 2);
    if (secs < COGS_EPOCH_1904) {
        errno = EIO;
        return -1;
    }
    base = secs - COGS_EPOCH_1904;
    off = (long)tz_minutes * 60L;      /* UTC = local - offset */
    if (off >= 0) {
        if (base < (unsigned long)off) {
            errno = EIO;
            return -1;
        }
        u = base - (unsigned long)off;
    } else {
        u = base + (unsigned long)(-off);
    }
    if (u > COGS_UNIX_MAX) {
        errno = EIO;
        return -1;
    }
    *out = u;
    return 0;
}

int cogs_aq_time_worthwhile(int hw_has_cogs)
{
    return hw_has_cogs != 0;
}

/* Submit one payload-free op and poll to its reply. 1 = reply payload is in
 * aq->buf (*len_out bytes); 0 = failed, errno set (ENODEV on ERROR $93,
 * ETIMEDOUT on the deadline, EIO on a transport error). Either way the
 * session is left for the caller to close (or to submit the next op). */
static int aq_time_txn(struct cogs_aq *aq, unsigned char op,
                       unsigned char want_op, unsigned deadline_ms,
                       void (*idle)(void), unsigned short *len_out)
{
    struct cogs_aq_event ev;

    if (cogs_aq_submit(aq, op, want_op, NULL, 0, deadline_ms) != 0)
        return 0;
    for (;;) {
        int r = cogs_aq_poll(aq, &ev);

        if (r < 0) {
            errno = EIO;
            return 0;
        }

        if (r == 0) {
            if (idle)
                idle();
            continue;
        }
        if (ev.kind == COGS_AQ_ERROR) {
            errno = ENODEV;
            return 0;
        }
        if (ev.kind == COGS_AQ_TIMEOUT) {
            errno = ETIMEDOUT;
            return 0;
        }
        if (ev.kind == want_op) {
            *len_out = ev.len;
            return 1;
        }
        /* Unrelated event for another transaction: keep polling. */
    }
}

int cogs_aq_random_once(struct cogs_aq *aq, unsigned char *out, unsigned len,
                        unsigned deadline_ms, void (*idle)(void))
{
    unsigned char req[1];
    unsigned done = 0;

    if (!aq || (!out && len)) {
        cogs_aq_close(aq);
        return -1;
    }
    while (done < len) {
        struct cogs_aq_event ev;
        unsigned want = len - done > COGS_RANDOM_MAX ? COGS_RANDOM_MAX
                                                     : len - done;
        int r, rlen;

        rlen = cogs_aq_random_build(want, req, sizeof req);
        if (rlen < 0 ||
            cogs_aq_submit(aq, COGS_RANDOM_OP, COGS_RANDOM_REPLY, req,
                           (unsigned)rlen, deadline_ms) != 0)
            goto fail;
        for (;;) {
            r = cogs_aq_poll(aq, &ev);
            if (r < 0)
                goto fail;
            if (r == 0) {
                if (idle)
                    idle();
                continue;
            }
            if (ev.kind == COGS_AQ_ERROR || ev.kind == COGS_AQ_TIMEOUT)
                goto fail;
            if (ev.kind == COGS_RANDOM_REPLY) {
                if (cogs_aq_random_parse(cogs_aq_payload(aq), ev.len,
                                         out + done, want) != 0)
                    goto fail;
                done += want;
                break;
            }
            /* some other event: the service counted it, keep polling */
        }
    }
    cogs_aq_close(aq);
    return 0;
fail:
    cogs_aq_close(aq);
    return -1;
}


int cogs_aq_time_once(struct cogs_aq *aq, unsigned long *out,
                      unsigned deadline_ms, void (*idle)(void))
{
    unsigned short len = 0;
    int tz = 0;

    if (!aq || !out)
        return -1;
    /* TIME: a valid nonzero NTP-synced Unix value wins outright. */
    if (aq_time_txn(aq, COGS_TIME_OP, COGS_TIME_REPLY, deadline_ms, idle,
                    &len) &&
        cogs_aq_time_parse(cogs_aq_payload(aq), len, out) == 0) {
        cogs_aq_close(aq);
        return 0;
    }
    /* A transport/deadline failure already set errno; a TIME reply that
     * parsed as "no clock yet" falls through to LOCALTIME. Only a hard
     * timeout ends the sequence here. */
    if (errno == ETIMEDOUT) {
        cogs_aq_close(aq);
        return -1;
    }
    /* PREFS for the timezone (default UTC when it will not say). */
    if (aq_time_txn(aq, COGS_PREFS_OP, COGS_PREFS_REPLY, deadline_ms, idle,
                    &len))
        (void)cogs_aq_prefs_tz_parse(cogs_aq_payload(aq), len, &tz);
    if (errno == ETIMEDOUT) {
        cogs_aq_close(aq);
        return -1;
    }
    /* LOCALTIME with the prefs offset. A short/malformed reply is EIO;
     * a valid byte of 0 or a garbled count is the no-clock ENODEV case,
     * reported by the parser as EIO -- normalize a well-formed but
     * unusable LOCALTIME reply to ENODEV so the caller reads "no clock". */
    if (aq_time_txn(aq, COGS_LOCALTIME_OP, COGS_LOCALTIME_REPLY, deadline_ms,
                    idle, &len) &&
        cogs_aq_localtime_parse(cogs_aq_payload(aq), len, tz, out) == 0) {
        cogs_aq_close(aq);
        return 0;
    }
    if (errno != ETIMEDOUT && errno != ENODEV)
        errno = len >= 6u ? ENODEV : EIO;
    cogs_aq_close(aq);
    return -1;
}

#ifdef COGS_LC
#pragma clang attribute pop
#endif

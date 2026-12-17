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
    aq->deadline = 0;
}

int cogs_aq_open(struct cogs_aq *aq, const struct cogs_aq_xport *x, void *ctx)
{
    if (!aq) {
        errno = EINVAL;
        return -1;
    }
    if (aq->state != COGS_AQ_CLOSED) {  /* this struct already owns a session */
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
    if (aq->state == COGS_AQ_BUSY) {     /* one transaction at a time */
        errno = EBUSY;
        return -1;
    }
    if (len > COGS_AQ_FRAME_MAX || (len && !payload)) {
        errno = EINVAL;
        return -1;
    }
    aq->buf[0] = op;
    aq->buf[1] = (unsigned char)len;
    aq->buf[2] = (unsigned char)(len >> 8);
    if (len)
        memcpy(aq->buf + 3, payload, len);
    if (aq->x->send(aq->ctx, aq->buf, 3 + len) != 0) {
        aq->last_err = (unsigned char)errno;
        aq->state = COGS_AQ_FAILED;
        return -1;
    }
    aq->pend_op = op;
    aq->want_op = want_op;
    aq->card_err = 0;
    aq->state = COGS_AQ_BUSY;
    aq->deadline = timeout_ms ? aq->x->now(aq->ctx) + timeout_ms : 0;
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
    /* A deadline first: the caller must learn about it even if the FIFO is
     * now holding an unrelated event. Signed difference, so a 32-bit tick
     * wrap does not turn into an early timeout. */
    if (aq->state == COGS_AQ_BUSY && aq->deadline &&
        (long)(aq->x->now(aq->ctx) - aq->deadline) >= 0) {
        aq->state = COGS_AQ_FAILED;
        aq->last_op = COGS_AQ_TIMEOUT;
        aq->last_err = (unsigned char)ETIMEDOUT;
        aq->deadline = 0;
        ev->kind = COGS_AQ_TIMEOUT;
        ev->card_err = 0;
        ev->len = 0;
        return 1;
    }
    r = aq->x->recv(aq->ctx, aq->buf, COGS_AQ_FRAME_MAX, &len, &op);
    if (r < 0) {
        aq->last_err = (unsigned char)errno;
        aq->state = COGS_AQ_FAILED;
        return -1;
    }
    if (r == 0)
        return 0;                       /* bounded, non-blocking: nothing yet */
    if (len > COGS_AQ_FRAME_MAX)
        len = COGS_AQ_FRAME_MAX;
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
        aq->deadline = 0;
        return 1;
    }
    if (op == COGS_AQ_DATA)
        return 1;                       /* the stream, not the end of it */
    if (aq->state == COGS_AQ_BUSY && op == aq->want_op) {
        aq->state = COGS_AQ_DONE;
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
    if (aq->state == COGS_AQ_BUSY) {    /* the single-FIFO owner rule */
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
static unsigned char hash_req[3 + COGS_HASH_MAX];

int cogs_aq_hash_once(struct cogs_aq *aq, const unsigned char *data,
                      unsigned len, unsigned char *md, unsigned deadline_ms,
                      void (*idle)(void))
{
    struct cogs_aq_event ev;
    int r, rlen;

    if (!aq || !md)
        return -1;
    rlen = cogs_aq_hash_build(data, len, hash_req, sizeof hash_req);
    if (rlen < 0 ||
        cogs_aq_submit(aq, COGS_HASH_OP, COGS_HASH_REPLY, hash_req,
                       (unsigned)rlen, deadline_ms) != 0) {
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

int cogs_aq_time_once(struct cogs_aq *aq, unsigned char op, unsigned char *out,
                      unsigned cap, unsigned *out_len, unsigned deadline_ms,
                      void (*idle)(void))
{
    struct cogs_aq_event ev;
    unsigned char want = (unsigned char)(op | 0x80);
    int r;

    if (!aq || !out || !out_len) {
        cogs_aq_close(aq);
        return -1;
    }
    if (cogs_aq_submit(aq, op, want, NULL, 0, deadline_ms) != 0)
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
        if (ev.kind == want) {
            unsigned n = ev.len < cap ? ev.len : cap;

            memcpy(out, cogs_aq_payload(aq), n);
            *out_len = n;
            cogs_aq_close(aq);
            return 0;
        }
        if (ev.kind == COGS_AQ_ERROR || ev.kind == COGS_AQ_TIMEOUT)
            goto fail;
        /* some other event: the service counted it, keep polling */
    }
fail:
    cogs_aq_close(aq);
    return -1;
}

#ifdef COGS_LC
#pragma clang attribute pop
#endif

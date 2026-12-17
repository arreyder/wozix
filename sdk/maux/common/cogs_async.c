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
    return hw_has_cogs && len <= COGS_HASH_MAX;
}

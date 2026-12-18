/* Host unit tests for the owned async A2CoGS FIFO service (A2-1384 Phase B).
 *
 * Pure C, no card and no SDK syscalls: cogs_async.c is transport-agnostic, so
 * a fake FIFO plus a fake clock walks every transition the 65C02 links --
 * submit vs bounded poll, interleaved DATA/HTTP_DONE/ERROR events, the
 * single-owner EBUSY lockout, the ENODEV fallback and the deadline.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include \
 *       cogs_async.c cogs_async_host_test.c -o cogs_async_host_test
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <cogs.h>

/* sdk/maux/include/errno.h's non-cc65 arm addresses _errno directly (the
 * LLVM-MOS library defines it; the host test owns the one definition). */
int _errno;

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

/* ---- a fake card FIFO ---------------------------------------------------- */

#define QMAX 8
#define SMAX 8

struct frame {
    unsigned char op;
    unsigned char payload[COGS_AQ_FRAME_MAX];
    unsigned len;
};

struct fake {
    int lease;              /* 1: some process owns the FIFOs */
    int lease_err;          /* when ours must fail: ENODEV or EBUSY */
    unsigned long clock;    /* milliseconds */
    struct frame q[QMAX];   /* what the card queued for us */
    int qh, qn;
    struct frame sent[SMAX];/* what we wrote to the card */
    int sn;
    int recv_err;
};

static int fx_acquire(void *ctx)
{
    struct fake *f = (struct fake *)ctx;
    if (f->lease_err) {
        errno = f->lease_err;
        return -1;
    }
    if (f->lease) {         /* another owner has it */
        errno = EBUSY;
        return -1;
    }
    f->lease = 1;
    return 0;
}

static void fx_release(void *ctx)
{
    struct fake *f = (struct fake *)ctx;
    f->lease = 0;
}

static int fx_send(void *ctx, const unsigned char *frame, unsigned len)
{
    struct fake *f = (struct fake *)ctx;
    struct frame *s;
    if (!f->lease) {
        errno = ENODEV;
        return -1;
    }
    if (f->sn >= SMAX) {
        errno = EBUSY;
        return -1;
    }
    s = &f->sent[f->sn];
    s->op = frame[0];
    s->len = (unsigned)frame[1] | (unsigned)frame[2] << 8;
    if (s->len > sizeof s->payload || len != 3 + s->len) {
        errno = EINVAL;
        return -1;
    }
    memcpy(s->payload, frame + 3, s->len);
    ++f->sn;
    return 0;
}

static int fx_recv(void *ctx, unsigned char *payload, unsigned cap,
                   unsigned *len, unsigned char *op)
{
    struct fake *f = (struct fake *)ctx;
    struct frame *r;
    if (f->recv_err) {
        errno = f->recv_err;
        return -1;
    }
    if (!f->qn)
        return 0;           /* nothing pending */
    r = &f->q[f->qh];
    *op = r->op;
    *len = r->len;
    memcpy(payload, r->payload, r->len <= cap ? r->len : cap);
    f->qh = (f->qh + 1) % QMAX;
    --f->qn;
    return 1;
}

static unsigned long fx_now(void *ctx)
{
    return ((struct fake *)ctx)->clock;
}

static void fx_push(struct fake *f, unsigned char op, const unsigned char *p, unsigned n)
{
    struct frame *r;
    if (f->qn >= QMAX)
        return;
    r = &f->q[(f->qh + f->qn) % QMAX];
    r->op = op;
    r->len = n;
    if (n)
        memcpy(r->payload, p, n);
    ++f->qn;
}

struct cogs_aq_xport XPORT = { fx_acquire, fx_release, fx_send, fx_recv, fx_now };

/* ---- cases -------------------------------------------------------------- */

static void test_fallbacks(void)
{
    static struct cogs_aq aq;
    static struct fake f;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    f.lease_err = ENODEV;
    check(cogs_aq_open(&aq, &XPORT, &f) == -1 && errno == ENODEV,
          "no card: open fails ENODEV");
    check(aq.state == COGS_AQ_CLOSED, "no card: the session stays closed");
    check(cogs_aq_submit(&aq, 0x00, 0x80, 0, 0, 0) == -1 && errno == EBADF,
          "no session: submit fails EBADF");
    {
        struct cogs_aq_event ev;
        check(cogs_aq_poll(&aq, &ev) == -1 && errno == EBADF,
              "no session: poll fails EBADF");
    }
    check(cogs_aq_open(0, &XPORT, &f) == -1 && errno == EINVAL,
          "a null session is EINVAL");
    errno = 0;
    check(cogs_aq_open(&aq, 0, 0) == -1 && errno == EINVAL,
          "a null transport is EINVAL");
}

static void test_single_owner(void)
{
    static struct cogs_aq a, b;
    static struct fake f;

    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    memset(&f, 0, sizeof f);
    f.lease = 1;                        /* someone else already owns the FIFOs */
    check(cogs_aq_open(&a, &XPORT, &f) == -1 && errno == EBUSY,
          "another owner: open fails EBUSY");

    f.lease = 0;
    check(cogs_aq_open(&a, &XPORT, &f) == 0 && a.state == COGS_AQ_IDLE,
          "first opener takes the lease");
    check(cogs_aq_open(&a, &XPORT, &f) == -1 && errno == EBUSY,
          "the same session cannot be opened twice");
    check(cogs_aq_open(&b, &XPORT, &f) == -1 && errno == EBUSY,
          "a second session cannot share the FIFOs");
    cogs_aq_close(&a);
    check(f.lease == 0, "close releases the lease");
    check(cogs_aq_open(&b, &XPORT, &f) == 0, "the next opener gets it");
    cogs_aq_close(&b);
}

static void test_submit_and_data(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static const unsigned char stream[] = { 0x48, 0x54, 0x54, 0x50 };
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "open for a transaction");
    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, "GET /", 5, 5000) == 0,
          "submit a request");
    check(aq.state == COGS_AQ_BUSY && aq.pend_op == 0x20 &&
              aq.want_op == COGS_AQ_HTTP_DONE,
          "the transaction is in flight");
    check(f.sn == 1 && f.sent[0].op == 0x20 && f.sent[0].len == 5 &&
              memcmp(f.sent[0].payload, "GET /", 5) == 0,
          "the frame on the wire is op, LEN_LO, LEN_HI, payload");
    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, 0, 0, 5000) == -1 &&
              errno == EBUSY,
          "a second submit while one is in flight is EBUSY");
    check(cogs_aq_write(&aq, "\x00\x00\x00", 3) == -1 && errno == EBUSY,
          "a raw write during a transaction is EBUSY");

    check(cogs_aq_poll(&aq, &ev) == 0, "an empty FIFO polls as 0 (non-blocking)");

    fx_push(&f, COGS_AQ_DATA, stream, sizeof stream);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_DATA &&
              ev.len == sizeof stream &&
              memcmp(cogs_aq_payload(&aq), stream, sizeof stream) == 0,
          "a DATA event carries the stream");
    check(aq.state == COGS_AQ_BUSY, "DATA does not end the transaction");

    fx_push(&f, COGS_AQ_HTTP_DONE, 0, 0);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_HTTP_DONE,
          "HTTP_DONE ends the transaction");
    check(aq.state == COGS_AQ_DONE && aq.matches == 1 && aq.deadline == 0,
          "the transaction is done and its deadline cleared");

    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == 0,
          "a new transaction may start from DONE");
    check(cogs_aq_poll(&aq, &ev) == 0, "bounded poll, no frame yet");
    cogs_aq_close(&aq);
}

static void test_interleaved_and_foreign(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static const unsigned char other[] = { 0x01, 0x02 };
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "open for interleaving");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 0) == 0,
          "submit with no deadline");

    f.clock = 100000UL;
    check(cogs_aq_poll(&aq, &ev) == 0, "timeout 0 means no deadline");

    fx_push(&f, COGS_AQ_DATA, other, sizeof other);
    fx_push(&f, COGS_AQ_HTTP_DONE, 0, 0);   /* somebody else's HTTP */
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_DATA,
          "first queued event is the DATA frame");
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_HTTP_DONE,
          "a foreign HTTP_DONE is still reported");
    check(aq.state == COGS_AQ_BUSY && aq.matches == 0 && aq.skipped == 1,
          "a foreign terminal event does not complete our transaction");

    fx_push(&f, 0x85, 0, 0);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == 0x85,
          "our own reply opcode is reported");
    check(aq.state == COGS_AQ_DONE && aq.matches == 1,
          "the matching reply completes the transaction");

    fx_push(&f, COGS_AQ_DATA, other, sizeof other);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_DATA,
          "a late DATA event after completion is still delivered");
    check(aq.state == COGS_AQ_DONE, "and does not reopen the transaction");
    cogs_aq_close(&aq);
}

static void test_error_and_timeout(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static const unsigned char refused[] = { 0xFF, 0x07 };
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "open for ERROR");
    check(cogs_aq_submit(&aq, 0x03, 0x83, "s", 1, 2000) == 0, "submit a command");
    fx_push(&f, COGS_AQ_ERROR, refused, sizeof refused);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_ERROR &&
              ev.card_err == 0x07,
          "ERROR carries the card's own code");
    check(aq.state == COGS_AQ_FAILED && aq.card_err == 0x07,
          "ERROR fails the transaction");

    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 100) == 0,
          "a transaction may start after a failure");
    f.clock += 101UL;
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_TIMEOUT && ev.len == 0,
          "the deadline produces one timeout event");
    check(aq.state == COGS_AQ_FAILED && aq.last_err == ETIMEDOUT,
          "the timeout fails the transaction");
    check(cogs_aq_poll(&aq, &ev) == 0, "the timeout is reported once, not again");

    f.recv_err = EIO;
    check(cogs_aq_poll(&aq, &ev) == -1 && errno == EIO,
          "a transport read error is passed through");
    check(aq.state == COGS_AQ_FAILED, "and fails the transaction");
    f.recv_err = 0;
    cogs_aq_close(&aq);
}

static void test_raw_write_and_reopen(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static const unsigned char frame[] = { 0x00, 0x00, 0x00 };
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "open for raw writes");
    check(cogs_aq_write(&aq, frame, sizeof frame) == 0,
          "a raw frame is allowed while nothing is in flight");
    check(cogs_aq_write(&aq, 0, 3) == -1 && errno == EINVAL,
          "a null raw frame is EINVAL");
    check(cogs_aq_write(&aq, frame, 2) == -1 && errno == EINVAL,
          "a short raw frame is EINVAL");
    cogs_aq_close(&aq);
    check(cogs_aq_write(&aq, frame, sizeof frame) == -1 && errno == EBADF,
          "a closed session cannot write");
    check(cogs_aq_poll(&aq, &ev) == -1 && errno == EBADF,
          "a closed session cannot poll");
    cogs_aq_close(&aq);
    check(1, "closing twice is harmless");
    check(cogs_aq_open(&aq, &XPORT, &f) == 0 && aq.state == COGS_AQ_IDLE,
          "the struct reopens cleanly");
    check(aq.matches == 0 && aq.skipped == 0 && aq.last_err == 0,
          "reopening clears the counters");
    cogs_aq_close(&aq);
}

static void test_limits(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static unsigned char big[COGS_AQ_FRAME_MAX + 1];
    struct cogs_aq_event ev;
    static const unsigned char spare[] = { 0x00 };

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "open for the limits");
    check(cogs_aq_submit(&aq, 0x31, 0xB1, 0, 1, 0) == -1 && errno == EINVAL,
          "a null payload with a length is EINVAL");
    memset(big, 0x41, sizeof big);
    check(cogs_aq_submit(&aq, 0x31, 0xB1, big, sizeof big, 0) == -1 &&
              errno == EINVAL,
          "a payload over COGS_AQ_FRAME_MAX is EINVAL");
    /* A2-1832: the payload is staged behind the 3-byte header in aq->buf,
     * so COGS_AQ_FRAME_MAX itself ran 3 bytes past the buffer. */
    check(cogs_aq_submit(&aq, 0x31, 0xB1, big, COGS_AQ_FRAME_MAX, 0) == -1 &&
              errno == EINVAL,
          "a payload of COGS_AQ_FRAME_MAX (3-byte staging overrun) is EINVAL");
    check(cogs_aq_submit(&aq, 0x31, 0xB1, big, COGS_AQ_FRAME_MAX - 3u, 0) == 0,
          "the maximum payload (COGS_AQ_FRAME_MAX - 3) is accepted");

    /* A payload longer than the receive buffer is cut, and the frame is
     * still consumed: the transport reports the true length. */
    fx_push(&f, COGS_AQ_DATA, spare, 0);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.len == 0,
          "a zero-length DATA frame is a valid event");
    cogs_aq_close(&aq);
}

int main(void)
{
    test_fallbacks();
    test_single_owner();
    test_submit_and_data();
    test_interleaved_and_foreign();
    test_error_and_timeout();
    test_raw_write_and_reopen();
    test_limits();
    printf("cogs_async: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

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
#define FAKE_PAYLOAD_MAX (COGS_AQ_FRAME_MAX + 80)

struct frame {
    unsigned char op;
    unsigned char payload[FAKE_PAYLOAD_MAX];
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
    int flush_on_acquire;   /* transport resync drops the stale FIFO */
    int part_active;        /* simulated resumable >128 B frame in progress */
    const unsigned char *part_data;
    unsigned part_len, part_off;
    unsigned char part_op;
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
    if (f->flush_on_acquire)
        f->qh = f->qn = 0;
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
    if (f->part_active) {
        unsigned chunk = f->part_len - f->part_off;
        if (chunk > cap)
            chunk = cap;
        if (chunk > 64)
            chunk = 64;
        memcpy(payload + f->part_off, f->part_data + f->part_off, chunk);
        f->part_off += chunk;
        if (f->part_off == f->part_len) {
            f->part_active = 0;
            *op = f->part_op;
            *len = f->part_len;
            return 1;
        }
        *len = f->part_off;   /* nonzero: partial frame owns payload */
        return 0;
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
    check(aq.state == COGS_AQ_QUARANTINED && aq.last_err == ETIMEDOUT,
          "the timeout quarantines the transaction");
    check(cogs_aq_poll(&aq, &ev) == -1 && errno == EIO,
          "the timeout is reported once, then polling fails EIO");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 100) == -1 && errno == EIO,
          "a quarantined session refuses a new submit with EIO");
    check(cogs_aq_poll(&aq, &ev) == -1 && errno == EIO,
          "a quarantined session polls fail-closed with EIO");

    cogs_aq_close(&aq);
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "open for a transport error");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 2000) == 0,
          "submit before the transport error");
    f.recv_err = EIO;
    check(cogs_aq_poll(&aq, &ev) == -1 && errno == EIO,
          "a transport read error is passed through");
    check(aq.state == COGS_AQ_QUARANTINED,
          "a transport read error quarantines the session");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 100) == -1 && errno == EIO,
          "the desynced session refuses a new submit");
    f.recv_err = 0;
    cogs_aq_close(&aq);
}

/* A2-4119 F1: raw 32-bit 60 Hz ticks, wrap-safe across both the old 16-bit
 * *17 wrap (65,536 ticks = 18.2 minutes) and the 32-bit wrap. */
static void test_clock_wrap_and_conversion(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    f.clock = 65530UL;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "wrap16: open");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == 0,
          "wrap16: submit 1000 ms at tick 65,530");
    f.clock = 65588UL;
    check(cogs_aq_poll(&aq, &ev) == 0,
          "wrap16: not expired one tick before 1000 ms");
    f.clock = 65589UL;
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_TIMEOUT,
          "wrap16: timeout fires across the 65,536 tick boundary");
    check(aq.state == COGS_AQ_QUARANTINED, "wrap16: quarantined on timeout");
    cogs_aq_close(&aq);

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    f.clock = 0xFFFFFFF0UL;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "wrap32: open");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == 0,
          "wrap32: submit at 0xFFFFFFF0");
    f.clock = 0x0000002AUL;
    check(cogs_aq_poll(&aq, &ev) == 0,
          "wrap32: not expired before the 32-bit wrap deadline");
    f.clock = 0x0000002BUL;
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_TIMEOUT,
          "wrap32: timeout fires across 0xFFFFFFFF -> 0");
    cogs_aq_close(&aq);

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    f.clock = COGS_AQ_CLOCK_BAD;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "clockbad: open");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == -1 && errno == EIO &&
              f.sn == 0 && aq.state == COGS_AQ_FAILED,
          "clockbad: a timed submit fails EIO without sending");
    f.clock = 1000UL;
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == 0,
          "clockbad: submit succeeds once the clock runs");
    f.clock = COGS_AQ_CLOCK_BAD;
    check(cogs_aq_poll(&aq, &ev) == -1 && errno == EIO &&
              aq.state == COGS_AQ_QUARANTINED,
          "clockbad: a vanishing clock fails EIO instead of hanging");
    cogs_aq_close(&aq);
}

/* A2-4119 F2: a late reply from a timed-out request must never complete
 * the next request; quarantine until an explicit reset/reopen. */
static void test_late_reply_quarantine(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    f.clock = 1000UL;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "late: open");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == 0,
          "late: first request in flight");
    f.clock = 1059UL;
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_TIMEOUT,
          "late: first request times out");
    check(aq.state == COGS_AQ_QUARANTINED, "late: session quarantined");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == -1 && errno == EIO &&
              f.sn == 1,
          "late: next submit fails EIO before any send");
    fx_push(&f, 0x85, (const unsigned char *)"\x01\x02", 2);
    check(cogs_aq_poll(&aq, &ev) == -1 && errno == EIO,
          "late: quarantined poll refuses to read the late reply");
    check(f.qn == 1 && aq.state == COGS_AQ_QUARANTINED,
          "late: the late reply is still queued and the session stays quarantined");

    /* Reopen is the explicit reset: the transport resync flushes the stale
     * queue (port acquire/clean=0 -> first-send flush), then a new request
     * completes only from its own reply. */
    f.flush_on_acquire = 1;
    cogs_aq_close(&aq);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0 && aq.state == COGS_AQ_IDLE,
          "late: close/reopen clears the quarantine");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == 0 && f.sn == 2,
          "late: the reopened session submits again");
    check(cogs_aq_poll(&aq, &ev) == 0,
          "late: no stale reply survives the reopen resync");
    fx_push(&f, 0x85, (const unsigned char *)"\x03\x04", 2);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == 0x85 && ev.len == 2 &&
              memcmp(cogs_aq_payload(&aq), "\x03\x04", 2) == 0,
          "late: the fresh reply completes the fresh request");

    /* Explicit reset: same transport, clears quarantine/counters and forces
     * a resync acquire. */
    f.clock = 0;
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == 0,
          "late: submit for explicit reset case");
    f.clock = 2000UL;
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_TIMEOUT &&
              aq.state == COGS_AQ_QUARANTINED,
          "late: second timeout quarantines again");
    check(cogs_aq_reset(&aq) == 0 && aq.state == COGS_AQ_IDLE &&
              f.qn == 0 && aq.skipped == 0 && aq.matches == 0,
          "late: cogs_aq_reset clears quarantine, queue and counters");
    check(cogs_aq_submit(&aq, 0x05, 0x85, 0, 0, 1000) == 0,
          "late: reset session submits again");
    cogs_aq_close(&aq);
}

/* A2-4119 F7: a transport that reports a payload longer than aq->buf is an
 * explicit error, never a silently truncated event. */
static void test_oversize_payload(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static unsigned char big[FAKE_PAYLOAD_MAX];
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    memset(big, 0x5A, sizeof big);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "oversize: open");
    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, "\x00\x00", 2, 1000) == 0,
          "oversize: request in flight");
    fx_push(&f, COGS_AQ_DATA, big, COGS_AQ_FRAME_MAX + 60u);
    check(cogs_aq_poll(&aq, &ev) == -1 && errno == EMSGSIZE &&
              aq.last_err == EMSGSIZE && aq.state == COGS_AQ_FAILED,
          "oversize: explicit EMSGSIZE error, no truncated event");
    check(cogs_aq_poll(&aq, &ev) == 0,
          "oversize: the frame was consumed and nothing is left");
    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, "\x00\x00", 2, 1000) == 0,
          "oversize: a fresh submit is allowed after the consumed error");
    big[0] = 0;                         /* socket 0 DATA payload */
    fx_push(&f, COGS_AQ_DATA, big, COGS_AQ_FRAME_MAX);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_DATA &&
              ev.len == COGS_AQ_FRAME_MAX &&
              memcmp(cogs_aq_payload(&aq), big, COGS_AQ_FRAME_MAX) == 0,
          "oversize: the exact COGS_AQ_FRAME_MAX payload still fits");
    cogs_aq_close(&aq);
}

/* A2-4119 F8: filter socket-scoped events by the in-flight request's socket. */
static void test_partial_rx_no_alias(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static unsigned char pp[200];
    struct cogs_aq_event ev;
    unsigned char frame[8] = { 0x20, 5, 0, 0, 'G', 'E', 'T', ' ' };
    int i, r, polls = 0;

    for (i = 0; i < (int)sizeof pp; i++)
        pp[i] = (unsigned char)(i + 17);
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "alias: open session");
    f.part_active = 1;
    f.part_data = pp;
    f.part_len = (unsigned)sizeof pp;
    f.part_off = 0;
    f.part_op = COGS_AQ_DATA;

    check(cogs_aq_poll(&aq, &ev) == 0,
          "alias: first poll starts a partial RX frame");
    check(f.part_off == 64 && aq.buf[0] == pp[0],
          "alias: partial prefix is staged in aq->buf");
    errno = 0;
    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, "GET /", 5, 1000) == -1 &&
              errno == EBUSY,
          "alias: submit during partial RX fails EBUSY");
    check(f.sn == 0 && aq.state == COGS_AQ_IDLE && aq.buf[0] == pp[0],
          "alias: rejected submit sends nothing and preserves partial prefix");
    errno = 0;
    check(cogs_aq_write(&aq, frame, sizeof frame) == -1 && errno == EBUSY,
          "alias: raw write during partial RX fails EBUSY");
    check(f.sn == 0 && aq.buf[0] == pp[0],
          "alias: rejected write preserves partial prefix");
    do {
        r = cogs_aq_poll(&aq, &ev);
        polls++;
    } while (r == 0 && polls < 10);
    check(r == 1 && ev.kind == COGS_AQ_DATA && ev.len == sizeof pp &&
              memcmp(cogs_aq_payload(&aq), pp, sizeof pp) == 0,
          "alias: resumed partial RX frame completes with payload intact");
    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, "GET /", 5, 1000) == 0 &&
              f.sn == 1,
          "alias: submit succeeds after the partial frame completes");
    cogs_aq_close(&aq);
}

static void test_socket_demux(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static const unsigned char http0[] = { 0, 0 };
    static const unsigned char http1[] = { 1, 0 };
    static const unsigned char err3[] = { 3, 9, 1, 'X' };
    static const unsigned char err0[] = { 0, 6, 1, 'X' };
    static const unsigned char errff[] = { 0xFF, 10, 1, 'X' };
    static const unsigned char done3[] = { 3, 0x2C, 0x01, 0, 0, 0, 0 };
    static const unsigned char done0[] = { 0, 0xC8, 0, 10, 0, 0, 0 };
    static const unsigned char done1[] = { 1, 0xC8, 0, 10, 0, 0, 0 };
    static const unsigned char data3[] = { 3, 'A', 'B' };
    static const unsigned char connected1[] = { 1, 0 };
    static const unsigned char connected2[] = { 2, 0 };
    static const unsigned char conn2[] = { 2, 0, 0, 0 };
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "demux: open");
    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, http0, sizeof http0, 1000) == 0,
          "demux: HTTP on socket 0 in flight");
    fx_push(&f, COGS_AQ_ERROR, err3, sizeof err3);
    check(cogs_aq_poll(&aq, &ev) == 0 && aq.state == COGS_AQ_BUSY &&
              aq.skipped == 1 && aq.card_err == 0,
          "demux: foreign socket 3 ERROR is counted skipped, not fatal");
    fx_push(&f, COGS_AQ_HTTP_DONE, done3, sizeof done3);
    check(cogs_aq_poll(&aq, &ev) == 0 && aq.state == COGS_AQ_BUSY &&
              aq.skipped == 2 && aq.matches == 0,
          "demux: foreign socket 3 HTTP_DONE is counted skipped");
    fx_push(&f, COGS_AQ_DATA, data3, sizeof data3);
    check(cogs_aq_poll(&aq, &ev) == 0 && aq.state == COGS_AQ_BUSY &&
              aq.skipped == 3,
          "demux: foreign socket 3 DATA is counted skipped");
    fx_push(&f, COGS_AQ_HTTP_DONE, done0, sizeof done0);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_HTTP_DONE &&
              ev.len == sizeof done0 && cogs_aq_payload(&aq)[0] == 0 &&
              aq.state == COGS_AQ_DONE && aq.matches == 1,
          "demux: socket 0 HTTP_DONE completes the transaction");

    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, http0, sizeof http0, 1000) == 0,
          "demux: second HTTP on socket 0");
    fx_push(&f, COGS_AQ_ERROR, err0, sizeof err0);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_ERROR &&
              ev.card_err == 6 && aq.state == COGS_AQ_FAILED,
          "demux: socket 0 ERROR still fails our transaction");
    f.sn = 0;
    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, http0, sizeof http0, 1000) == 0,
          "demux: third HTTP on socket 0");
    fx_push(&f, COGS_AQ_ERROR, errff, sizeof errff);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_ERROR &&
              ev.card_err == 10 && aq.state == COGS_AQ_FAILED,
          "demux: command-scoped ERROR $FF still fails our transaction");

    check(cogs_aq_submit(&aq, 0x20, COGS_AQ_HTTP_DONE, http1, sizeof http1, 1000) == 0,
          "demux: HTTP on socket 1");
    fx_push(&f, COGS_AQ_HTTP_DONE, done0, sizeof done0);
    check(cogs_aq_poll(&aq, &ev) == 0 && aq.state == COGS_AQ_BUSY &&
              aq.skipped == 4,
          "demux: socket 0 HTTP_DONE cannot complete socket 1");
    fx_push(&f, COGS_AQ_HTTP_DONE, done3, sizeof done3);
    check(cogs_aq_poll(&aq, &ev) == 0 && aq.state == COGS_AQ_BUSY &&
              aq.skipped == 5,
          "demux: socket 3 HTTP_DONE cannot complete socket 1");
    check(cogs_aq_submit(&aq, 0x10, 0x90, conn2, sizeof conn2, 1000) == -1 &&
              errno == EBUSY,
          "demux: socket 1 is still busy");
    fx_push(&f, COGS_AQ_DATA, (const unsigned char *)"\x01\xAA", 2);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_DATA &&
              ev.len == 2 && aq.state == COGS_AQ_BUSY,
          "demux: a matching socket 1 DATA frame does not end the transaction");
    fx_push(&f, COGS_AQ_HTTP_DONE, done0, sizeof done0);
    fx_push(&f, COGS_AQ_HTTP_DONE, done0, sizeof done0);
    check(cogs_aq_poll(&aq, &ev) == 0 && cogs_aq_poll(&aq, &ev) == 0 &&
              aq.skipped == 7 && aq.state == COGS_AQ_BUSY,
          "demux: two more foreign socket 0 completions skipped");
    fx_push(&f, COGS_AQ_HTTP_DONE, done1, sizeof done1);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_HTTP_DONE &&
              cogs_aq_payload(&aq)[0] == 1 && aq.state == COGS_AQ_DONE,
          "demux: socket 1 HTTP_DONE completes the socket 1 request");

    check(cogs_aq_submit(&aq, 0x10, 0x90, conn2, sizeof conn2, 1000) == 0,
          "demux: CONNECT on socket 2");
    fx_push(&f, 0x90, connected1, sizeof connected1);
    check(cogs_aq_poll(&aq, &ev) == 0 && aq.state == COGS_AQ_BUSY,
          "demux: foreign CONNECTED socket 1 is skipped");
    fx_push(&f, 0x90, connected2, sizeof connected2);
    check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == 0x90 &&
              aq.state == COGS_AQ_DONE,
          "demux: CONNECTED socket 2 completes the CONNECT");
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
    test_clock_wrap_and_conversion();
    test_late_reply_quarantine();
    test_oversize_payload();
    test_partial_rx_no_alias();
    test_socket_demux();
    test_raw_write_and_reopen();
    test_limits();
    printf("cogs_async: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

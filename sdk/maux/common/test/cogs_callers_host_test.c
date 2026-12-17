/* Host frame-fixture oracle for the A2-1397 Phase C callers (RESOLVE $0B,
 * RANDOM $31, the pkg HASH $30 shape) on top of the owned async service.
 *
 * Pure C, no card: cogs_async.c is transport-agnostic and this file supplies
 * a scripted fake FIFO, exactly like cogs_async_host_test.c (A2-1384). It
 * proves, for each wired caller:
 *   - the request payload the caller builds,
 *   - the reply it parses (success, the card's result codes, malformed),
 *   - the absent-card and busy-lease fallbacks,
 *   - ERROR and deadline handling.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include \
 *       cogs_async.c cogs_callers_host_test.c -o cogs_callers_host_test
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <cogs.h>

#include "cogs_time.h"   /* the app's pure $85/$8F parsers, -I apps/maux */

/* sdk/maux/include/errno.h's non-cc65 arm addresses _errno directly. */
int _errno;

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond)
        printf("ok: %s\n", what);
    else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

/* ---- a fake card FIFO ---------------------------------------------------- */

#define QMAX 4
#define SMAX 4

struct frame {
    unsigned char op;
    unsigned char payload[COGS_AQ_FRAME_MAX];
    unsigned len;
};

struct fake {
    int lease;
    int lease_err;
    unsigned acq, rel;
    unsigned long clock;
    struct frame q[QMAX];
    int qh, qn;
    struct frame sent[SMAX];
    int sn;
};

static int fx_acquire(void *ctx)
{
    struct fake *f = (struct fake *)ctx;

    if (f->lease_err) {
        errno = f->lease_err;
        return -1;
    }
    if (f->lease) {
        errno = EBUSY;
        return -1;
    }
    f->lease = 1;
    ++f->acq;
    return 0;
}

static void fx_release(void *ctx)
{
    struct fake *f = (struct fake *)ctx;

    f->lease = 0;
    ++f->rel;
}

static int fx_send(void *ctx, const unsigned char *frame, unsigned len)
{
    struct fake *f = (struct fake *)ctx;
    struct frame *s;

    if (!f->lease || f->sn >= SMAX) {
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

    if (!f->qn)
        return 0;
    r = &f->q[f->qh];
    *op = r->op;
    *len = r->len;
    memcpy(payload, r->payload, r->len <= cap ? r->len : cap);
    f->qh = (f->qh + 1) % QMAX;
    --f->qn;
    return 1;
}

static unsigned long fx_now(void *ctx) { return ((struct fake *)ctx)->clock; }

static void fx_push(struct fake *f, unsigned char op,
                    const unsigned char *p, unsigned n)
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

static const struct cogs_aq_xport XPORT = {
    fx_acquire, fx_release, fx_send, fx_recv, fx_now
};

/* ---- RESOLVE ($0B) ------------------------------------------------------- */

static void test_resolve(void)
{
    unsigned char req[COGS_RESOLVE_NAME_MAX + 1];
    unsigned char addrs[4][4];
    int n;

    check(cogs_aq_resolve_build("example.com", req, sizeof req) == 11 &&
          memcmp(req, "example.com", 11) == 0,
          "resolve: build keeps the name verbatim");
    check(cogs_aq_resolve_build("", req, sizeof req) == -1 && errno == EINVAL,
          "resolve: empty name is EINVAL");
    check(cogs_aq_resolve_build("x", req, 0) == -1,
          "resolve: too-small buffer is rejected");
    {
        char big[COGS_RESOLVE_NAME_MAX + 2];
        memset(big, 'a', sizeof big - 1);
        big[sizeof big - 1] = '\0';
        check(cogs_aq_resolve_build(big, req, sizeof req) == -1 &&
              errno == EINVAL, "resolve: 256-byte name is rejected");
    }
    {
        const unsigned char ok[] = { 0, 2, 93, 184, 216, 34, 1, 2, 3, 4 };
        n = cogs_aq_resolve_parse(ok, sizeof ok, addrs, 4);
        check(n == 2 && addrs[0][0] == 93 && addrs[0][3] == 34 &&
              addrs[1][0] == 1 && addrs[1][3] == 4,
              "resolve: result 0 parses naddr and the addresses");
    }
    {
        const unsigned char dnsfail[] = { 2, 0 };
        check(cogs_aq_resolve_parse(dnsfail, sizeof dnsfail, addrs, 4) == -1 &&
              errno == ENOENT, "resolve: DNS_FAIL is ENOENT");
    }
    {
        const unsigned char nojoin[] = { 1, 0 };
        check(cogs_aq_resolve_parse(nojoin, sizeof nojoin, addrs, 4) == -1 &&
              errno == EHOSTUNREACH, "resolve: NOT_JOINED is EHOSTUNREACH");
    }
    {
        const unsigned char shortp[] = { 0, 4, 1, 2, 3, 4 };
        check(cogs_aq_resolve_parse(shortp, sizeof shortp, addrs, 4) == -1 &&
              errno == EIO, "resolve: truncated address list is EIO");
    }
    {
        const unsigned char over[] = { 0, 5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10,
                                       11, 12, 13, 14, 15, 16, 17, 18, 19, 20 };
        check(cogs_aq_resolve_parse(over, sizeof over, addrs, 4) == -1,
              "resolve: naddr > 4 is rejected");
    }
    check(cogs_aq_resolve_worthwhile(1) == 1 &&
          cogs_aq_resolve_worthwhile(0) == 0,
          "resolve: hwcap gate is exact");
}

/* ---- RANDOM ($31) -------------------------------------------------------- */

static void test_random(void)
{
    unsigned char req[1], out[8];

    check(cogs_aq_random_build(4, req, sizeof req) == 1 && req[0] == 4,
          "random: count byte is the payload");
    check(cogs_aq_random_build(255, req, sizeof req) == 1 && req[0] == 255,
          "random: 255 is the largest whole request");
    check(cogs_aq_random_build(0, req, sizeof req) == -1 && errno == EINVAL,
          "random: count 0 is EINVAL (the card calls it BAD_FRAME)");
    check(cogs_aq_random_build(256, req, sizeof req) == -1,
          "random: count 256 does not fit the one-byte count");
    {
        const unsigned char bytes[] = { 0xDE, 0xAD, 0xBE, 0xEF };
        check(cogs_aq_random_parse(bytes, sizeof bytes, out, 4) == 0 &&
              out[0] == 0xDE && out[3] == 0xEF,
              "random: a whole $B1 reply copies");
        check(cogs_aq_random_parse(bytes, 3, out, 4) == -1 && errno == EIO,
              "random: a short reply is EIO (fall back)");
    }
    check(cogs_aq_random_worthwhile(1, 8) == 1 &&
          cogs_aq_random_worthwhile(1, 0) == 0 &&
          cogs_aq_random_worthwhile(0, 8) == 0,
          "random: hwcap and a nonzero length gate it");
}

/* ---- RANDOM ($31) through one owned session (A2-1413) -------------------
 * /bin/rand's card path: cogs_aq_random_once() fills len bytes (chunked at
 * 255), closes the session on every path and never leaks the lease.  A
 * scripted $B1 reply with a non-zero pattern pins the exact bytes; ERROR,
 * a short reply, a mid-stream failure and a deadline each fall back with
 * the session closed and no retry. */

static struct fake *rand_fake;

static void rand_tick(void) { rand_fake->clock += 100; }

static void test_random_once(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static unsigned char out[300], want[300];
    unsigned i;

    for (i = 0; i < sizeof want; ++i)
        want[i] = (unsigned char)(0xA5 ^ (i * 31));

    /* (a) the happy path: exact bytes, one frame, session closed. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "random: session opens");
    fx_push(&f, COGS_RANDOM_REPLY, want, 16);
    check(cogs_aq_random_once(&aq, out, 16, 1000, NULL) == 0 &&
          memcmp(out, want, 16) == 0,
          "random: the card's $B1 bytes are exact");
    check(f.sn == 1 && f.sent[0].op == COGS_RANDOM_OP &&
          f.sent[0].len == 1 && f.sent[0].payload[0] == 16,
          "random: one frame, one count byte");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "random: success closes the session");
    {
        int nz = 0;
        for (i = 0; i < 16; ++i)
            nz |= out[i];
        check(nz != 0, "random: the reply carries non-zero entropy");
    }

    /* 300 bytes: two frames, 255 then 45, in order. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "random: chunk session opens");
    fx_push(&f, COGS_RANDOM_REPLY, want, 255);
    fx_push(&f, COGS_RANDOM_REPLY, want + 255, 45);
    check(cogs_aq_random_once(&aq, out, 300, 1000, NULL) == 0 &&
          memcmp(out, want, 300) == 0,
          "random: 300 bytes chunk 255+45 in order");
    check(f.sn == 2 && f.sent[0].payload[0] == 255 &&
          f.sent[1].payload[0] == 45,
          "random: one count byte per chunk");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "random: chunking closes the session once");

    /* (c) ERROR $93: one event, no retry, session closed. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "random: error session opens");
    {
        const unsigned char err[] = { 0xFF, 6 };
        fx_push(&f, COGS_AQ_ERROR, err, sizeof err);
    }
    check(cogs_aq_random_once(&aq, out, 16, 1000, NULL) == -1 && f.sn == 1,
          "random: ERROR falls back after one submit");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "random: ERROR closes the session");

    /* A short $B1 reply is EIO and falls back, closed. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "random: short session opens");
    fx_push(&f, COGS_RANDOM_REPLY, want, 3);
    check(cogs_aq_random_once(&aq, out, 16, 1000, NULL) == -1,
          "random: a short reply falls back");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "random: short reply closes the session");

    /* A mid-stream failure after one good chunk still releases the lease. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "random: midstream session opens");
    fx_push(&f, COGS_RANDOM_REPLY, want, 255);
    fx_push(&f, COGS_AQ_ERROR, want, 2);
    check(cogs_aq_random_once(&aq, out, 300, 1000, NULL) == -1 && f.sn == 2,
          "random: a second-chunk ERROR falls back");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "random: midstream failure releases the lease");

    /* The deadline: a silent card yields one TIMEOUT through the idle wait. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    rand_fake = &f;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "random: silent session opens");
    check(cogs_aq_random_once(&aq, out, 16, 10, rand_tick) == -1 && f.sn == 1,
          "random: a silent card falls back at the deadline");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "random: deadline closes the session");

    /* (b) absent and busy: no session, no FIFO write, no leak. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_random_once(&aq, out, 16, 1000, NULL) == -1 &&
          f.sn == 0 && f.acq == 0 && f.rel == 0,
          "random: a closed session falls back without a send");
    f.lease = 1;
    check(cogs_aq_open(&aq, &XPORT, &f) == -1 && errno == EBUSY && f.sn == 0,
          "random: a busy lease fails EBUSY without touching the FIFO");
    f.lease = 0;
    f.lease_err = ENODEV;
    check(cogs_aq_open(&aq, &XPORT, &f) == -1 && errno == ENODEV,
          "random: an absent card fails ENODEV");
    check(f.acq == f.rel, "random: the failed opens never took a lease");
}

/* ---- TIME ($05) / LOCALTIME ($0F) through one owned session (A2-1415) ---
 * timesync --cogs' path: cogs_aq_time_once() submits one payload-free clock
 * op, copies the reply payload and closes the session on every path.  A
 * scripted $85/$8F reply pins the exact bytes and the app's own parser
 * proves them; ERROR, a short reply, a stray event and a deadline all
 * release the lease. */

static struct fake *time_fake;

static void time_tick(void) { time_fake->clock += 100; }

static void test_time_once(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static const unsigned char t85[4] = { 0x3D, 0x4C, 0x5B, 0x6A };
    unsigned char out[8];
    unsigned long u;
    unsigned n;

    /* (a) TIME: exact payload, one payload-free frame, session closed. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time: session opens");
    fx_push(&f, COGS_REPLY_TIME, t85, sizeof t85);
    check(cogs_aq_time_once(&aq, COGS_OP_TIME, out, sizeof out, &n, 1000,
                            NULL) == 0 && n == 4 && memcmp(out, t85, 4) == 0,
          "time: the $85 payload is exact");
    check(cogs_time_payload(out, n, &u) == 0 && u == 0x6A5B4C3DUL,
          "time: the app parser reads the LE seconds");
    check(f.sn == 1 && f.sent[0].op == COGS_OP_TIME && f.sent[0].len == 0,
          "time: one payload-free TIME frame");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time: success closes the session");

    /* (a) LOCALTIME: the 1904 payload, parsed with the prefs tz offset. */
    {
        unsigned char t8f[6];
        unsigned long local = 1709164800UL + COGS_EPOCH_1904 + 330UL * 60UL;

        t8f[0] = 1;
        t8f[1] = 1;
        t8f[2] = (unsigned char)local;
        t8f[3] = (unsigned char)(local >> 8);
        t8f[4] = (unsigned char)(local >> 16);
        t8f[5] = (unsigned char)(local >> 24);
        memset(&aq, 0, sizeof aq);
        memset(&f, 0, sizeof f);
        check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time: local session opens");
        fx_push(&f, COGS_REPLY_LOCALTIME, t8f, sizeof t8f);
        check(cogs_aq_time_once(&aq, COGS_OP_LOCALTIME, out, sizeof out, &n,
                                1000, NULL) == 0 && n == 6 &&
              memcmp(out, t8f, 6) == 0,
              "time: the $8F payload is exact");
        check(cogs_localtime_payload(out, n, 330, &u) == 0 &&
              u == 1709164800UL,
              "time: LOCALTIME minus the tz offset is the Unix clock");
        check(f.sent[0].op == COGS_OP_LOCALTIME && f.sent[0].len == 0 &&
              aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
              "time: LOCALTIME closes the session");
    }

    /* A short $85 reply is copied and left to the parser to refuse; the
     * lease is still released. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time: short session opens");
    fx_push(&f, COGS_REPLY_TIME, t85, 2);
    check(cogs_aq_time_once(&aq, COGS_OP_TIME, out, sizeof out, &n, 1000,
                            NULL) == 0 && n == 2 &&
          cogs_time_payload(out, n, &u) == -1,
          "time: a short reply is left to the parser");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time: short reply releases the lease");

    /* A stray DATA event is skipped, not mistaken for the reply. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time: stray session opens");
    {
        const unsigned char stray[] = { 1, 2, 3 };
        fx_push(&f, COGS_AQ_DATA, stray, sizeof stray);
    }
    fx_push(&f, COGS_REPLY_TIME, t85, sizeof t85);
    check(cogs_aq_time_once(&aq, COGS_OP_TIME, out, sizeof out, &n, 1000,
                            NULL) == 0 && n == 4 && memcmp(out, t85, 4) == 0,
          "time: a stray event is skipped for the $85 reply");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time: the stray path closes the session");

    /* (c) ERROR $93: one event, no retry, session closed. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time: error session opens");
    {
        const unsigned char err[] = { 0xFF, 6 };
        fx_push(&f, COGS_AQ_ERROR, err, sizeof err);
    }
    check(cogs_aq_time_once(&aq, COGS_OP_TIME, out, sizeof out, &n, 1000,
                            NULL) == -1 && f.sn == 1,
          "time: ERROR falls back after one submit");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time: ERROR closes the session");

    /* The deadline: a silent card yields one TIMEOUT through the idle wait. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    time_fake = &f;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time: silent session opens");
    check(cogs_aq_time_once(&aq, COGS_OP_TIME, out, sizeof out, &n, 10,
                            time_tick) == -1 && f.sn == 1,
          "time: a silent card falls back at the deadline");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time: deadline closes the session");

    /* (b) absent and busy: no session, no FIFO write, no lease. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_time_once(&aq, COGS_OP_TIME, out, sizeof out, &n, 1000,
                            NULL) == -1 && f.sn == 0 && f.acq == 0 &&
          f.rel == 0,
          "time: a closed session falls back without a send");
    f.lease_err = ENODEV;
    check(cogs_aq_open(&aq, &XPORT, &f) == -1 && errno == ENODEV && f.sn == 0,
          "time: an absent card fails ENODEV without touching the FIFO");
    f.lease_err = EBUSY;
    check(cogs_aq_open(&aq, &XPORT, &f) == -1 && errno == EBUSY && f.sn == 0,
          "time: a busy lease fails EBUSY without touching the FIFO");
    check(f.acq == f.rel, "time: the failed opens never took a lease");
}

/* ---- A2-1422: a short $B0 reply is terminal, not a hang ----------------
 * cogs_aq_poll marks the session DONE on the $B0 opcode even when the
 * payload fails the 32-byte digest parse; before the fix the helper kept
 * polling that DONE session (no deadline, no further event) forever.  The
 * fake FIFO answers with 31 bytes: the helper must return -1 at once and
 * release the lease. */

static void test_hash_short_reply(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static const unsigned char short_digest[31] = { 1, 2, 3 };
    unsigned char md[32];

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "hash-short: session opens");
    fx_push(&f, COGS_HASH_REPLY, short_digest, sizeof short_digest);
    check(cogs_aq_hash_once(&aq, (const unsigned char *)"abc", 3, md, 1000,
                            NULL) == -1,
          "hash-short: a 31-byte $B0 reply falls back immediately");
    check(f.sn == 1 && aq.state == COGS_AQ_CLOSED && f.lease == 0 &&
          f.acq == f.rel,
          "hash-short: the session is closed and the lease released");
}

/* ---- HASH ($30), the pkg shape ------------------------------------------- */

static void test_hash(void)
{
    /* SHA-256("abc"), FIPS 180-4. */
    static const unsigned char abc_digest[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
    };
    unsigned char req[16], out[32];

    check(cogs_aq_hash_build((const unsigned char *)"abc", 3, req,
                             sizeof req) == 6 &&
          req[0] == 0 && req[1] == 3 && req[2] == 0 && req[3] == 'a',
          "hash: pkg-shape build is algo 0, LE16 length, data");
    check(cogs_aq_hash_digest(abc_digest, 32, out) == 0 &&
          memcmp(out, abc_digest, 32) == 0,
          "hash: a whole $B0 reply yields the 32-byte digest");
    check(cogs_aq_hash_digest(abc_digest, 31, out) == -1,
          "hash: a short digest reply is refused");
    check(cogs_aq_hash_worthwhile(1, COGS_HASH_AQ_MAX) == 1 &&
          cogs_aq_hash_worthwhile(1, COGS_HASH_AQ_MAX + 1) == 0 &&
          cogs_aq_hash_worthwhile(1, COGS_HASH_MAX) == 0 &&
          cogs_aq_hash_worthwhile(0, 10) == 0,
          "hash: only a proven CoGS and the service frame qualify");
}

/* ---- sha256sum's card path (A2-1403) ------------------------------------
 * The sbase port (ports/sbase/patches/0008) offers whole inputs to HASH $30
 * through cogs_open_default() + cogs_aq_hash_once(): build, submit, poll to
 * the $B0 reply, copy the digest, close -- on success and on every failure
 * path.  The fake card answers with the real SHA-256 constants of three
 * inputs, so framing and parse are pinned end to end; the acquire/release
 * counters prove the lease never leaks. */

static unsigned char sha_vec[COGS_HASH_AQ_MAX];
static struct fake *sha_fake;

static void sha_tick(void) { sha_fake->clock += 100; }

static void digest_hex(const char *hex, unsigned char *out)
{
    unsigned i, k;

    for (i = 0; i < COGS_HASH_DIGEST; ++i) {
        unsigned v = 0;
        for (k = 0; k < 2; ++k) {
            char c = hex[2 * i + k];
            v <<= 4;
            v |= (unsigned)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
        }
        out[i] = (unsigned char)v;
    }
}

static void test_sha256sum(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    static const char *const hex[3] = {
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "6dccd2c1c4f5c209480e1e6568b3af544bb8f26728a2864d48aaa9579339f038",
    };
    static const unsigned lens[3] = { 0, 3, COGS_HASH_AQ_MAX };
    unsigned char want[COGS_HASH_DIGEST], md[COGS_HASH_DIGEST];
    static unsigned char big[COGS_HASH_AQ_MAX + 1];
    unsigned i;

    for (i = 0; i < sizeof sha_vec; ++i)
        sha_vec[i] = (unsigned char)i;
    for (i = 0; i < sizeof big; ++i)
        big[i] = (unsigned char)(i * 7);

    for (i = 0; i < 3; ++i) {
        const unsigned char *data = i == 1 ? (const unsigned char *)"abc" : sha_vec;
        char what[96];

        memset(&aq, 0, sizeof aq);
        memset(&f, 0, sizeof f);
        sha_fake = &f;
        digest_hex(hex[i], want);
        check(cogs_aq_open(&aq, &XPORT, &f) == 0, "sha256: session opens");
        fx_push(&f, COGS_HASH_REPLY, want, sizeof want);
        snprintf(what, sizeof what, "sha256: %u-byte vector digests", lens[i]);
        check(cogs_aq_hash_once(&aq, data, lens[i], md, 1000, NULL) == 0 &&
              memcmp(md, want, sizeof want) == 0, what);
        check(f.sn == 1 && f.sent[0].op == COGS_HASH_OP &&
              f.sent[0].len == 3 + lens[i] && f.sent[0].payload[0] == 0,
              "sha256: one HASH frame, algo 0, LE16 length");
        check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
              "sha256: success closes the session");
    }

    /* Over the owned service's frame cap: refused before the FIFO is
     * touched -- the caller's cue to use the 65C02 software engine. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "sha256: cap session opens");
    check(cogs_aq_hash_once(&aq, big, COGS_HASH_AQ_MAX + 1, md, 1000, NULL) == -1 &&
          f.sn == 0, "sha256: over the service frame falls back without a send");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "sha256: cap fallback closes the session");

    /* ERROR $93: the card refuses; one event, no retry, session closed. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    sha_fake = &f;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "sha256: error session opens");
    {
        const unsigned char err[] = { 0xFF, 6 };
        fx_push(&f, COGS_AQ_ERROR, err, sizeof err);
    }
    check(cogs_aq_hash_once(&aq, (const unsigned char *)"abc", 3, md, 1000, NULL) == -1 &&
          f.sn == 1, "sha256: ERROR falls back after one submit");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "sha256: ERROR closes the session");

    /* The deadline: a silent card yields one TIMEOUT through the idle wait. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    sha_fake = &f;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "sha256: silent session opens");
    check(cogs_aq_hash_once(&aq, (const unsigned char *)"abc", 3, md, 10, sha_tick) == -1,
          "sha256: a silent card falls back at the deadline");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "sha256: deadline closes the session");
}

/* ---- cogs_aq_resolve_once (A2-1416) -------------------------------------
 * The owned-service RESOLVE helper: one $0B submit, poll to the $8B reply,
 * digest the first IPv4 and close the session on every path.  The scripted
 * FIFO covers the reply, DNS_FAIL, a malformed address list, ERROR and the
 * deadline; the open-level ENODEV/EBUSY fallbacks are the transaction tests
 * below. */

static void test_resolve_once(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    uint32_t ip = 0;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    sha_fake = &f;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "resolve-once: session opens");
    {
        const unsigned char ok[] = { 0, 1, 93, 184, 216, 34 };
        fx_push(&f, COGS_RESOLVE_REPLY, ok, sizeof ok);
    }
    check(cogs_aq_resolve_once(&aq, "example.com", &ip, 1000, NULL) == 0 &&
          ip == 0x5DB8D822u, "resolve-once: $8B reply fills the IPv4");
    check(f.sn == 1 && f.sent[0].op == COGS_RESOLVE_OP && f.sent[0].len == 11,
          "resolve-once: one $0B frame carries the name");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "resolve-once: success closes the session");

    /* DNS_FAIL: result 2, no addresses -> ENOENT (the UDP path follows). */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "resolve-once: fail session opens");
    {
        const unsigned char nf[] = { 2, 0 };
        fx_push(&f, COGS_RESOLVE_REPLY, nf, sizeof nf);
    }
    check(cogs_aq_resolve_once(&aq, "nope.invalid", &ip, 1000, NULL) == -1 &&
          errno == ENOENT, "resolve-once: DNS_FAIL is ENOENT");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "resolve-once: DNS_FAIL closes the session");

    /* A truncated address list (naddr 1 but only two bytes) is refused. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "resolve-once: short session opens");
    {
        const unsigned char short_[] = { 0, 1, 93, 184 };
        fx_push(&f, COGS_RESOLVE_REPLY, short_, sizeof short_);
    }
    check(cogs_aq_resolve_once(&aq, "example.com", &ip, 1000, NULL) == -1 &&
          errno == ENOENT, "resolve-once: a truncated address list is refused");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "resolve-once: malformed reply closes the session");

    /* ERROR $93: the card refused; EHOSTUNREACH and one submit. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "resolve-once: error session opens");
    {
        const unsigned char err[] = { 0xFF, 6 };
        fx_push(&f, COGS_AQ_ERROR, err, sizeof err);
    }
    check(cogs_aq_resolve_once(&aq, "example.com", &ip, 1000, NULL) == -1 &&
          errno == EHOSTUNREACH && f.sn == 1,
          "resolve-once: ERROR is EHOSTUNREACH after one submit");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "resolve-once: ERROR closes the session");

    /* The deadline: a silent card, one TIMEOUT through the idle wait. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    sha_fake = &f;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "resolve-once: silent session opens");
    check(cogs_aq_resolve_once(&aq, "example.com", &ip, 10, sha_tick) == -1 &&
          errno == ETIMEDOUT, "resolve-once: a silent card is ETIMEDOUT");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "resolve-once: deadline closes the session");
}

/* ---- transactions over the scripted FIFO --------------------------------- */

static void test_transactions(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    struct cogs_aq_event ev;

    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "txn: session opens");

    /* RESOLVE end to end, exactly the way resolve_cogs.c drives it. */
    {
        unsigned char req[16];
        unsigned char addrs[4][4];
        int rlen = cogs_aq_resolve_build("example.com", req, sizeof req);

        check(cogs_aq_submit(&aq, COGS_RESOLVE_OP, COGS_RESOLVE_REPLY,
                             req, (unsigned)rlen, 1000) == 0 &&
              f.sn == 1 && f.sent[0].op == COGS_RESOLVE_OP &&
              f.sent[0].len == 11,
              "txn: RESOLVE submits op $0B with the name");
        {
            const unsigned char reply[] = { 0, 1, 93, 184, 216, 34 };
            fx_push(&f, COGS_RESOLVE_REPLY, reply, sizeof reply);
        }
        check(cogs_aq_poll(&aq, &ev) == 1 &&
              ev.kind == COGS_RESOLVE_REPLY &&
              cogs_aq_resolve_parse(cogs_aq_payload(&aq), ev.len,
                                    addrs, 4) == 1 &&
              addrs[0][0] == 93 && addrs[0][3] == 34,
              "txn: the $8B reply completes and parses");
        check(aq.state == COGS_AQ_DONE, "txn: RESOLVE reaches DONE");
    }

    /* RANDOM end to end, the way random.c drives it. */
    {
        unsigned char req[1], out[4];
        int rlen = cogs_aq_random_build(4, req, sizeof req);

        check(cogs_aq_submit(&aq, COGS_RANDOM_OP, COGS_RANDOM_REPLY,
                             req, (unsigned)rlen, 1000) == 0,
              "txn: RANDOM submits op $31 with the count");
        fx_push(&f, COGS_RANDOM_REPLY, (const unsigned char *)"\x01\x02\x03\x04", 4);
        check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_RANDOM_REPLY &&
              cogs_aq_random_parse(cogs_aq_payload(&aq), ev.len, out, 4) == 0 &&
              out[0] == 1 && out[3] == 4,
              "txn: the $B1 reply completes and parses");
    }

    /* The card refuses: ERROR $93 with its own code, exactly once. */
    {
        unsigned char req[1], out[4];
        int rlen = cogs_aq_random_build(4, req, sizeof req);

        check(cogs_aq_submit(&aq, COGS_RANDOM_OP, COGS_RANDOM_REPLY,
                             req, (unsigned)rlen, 1000) == 0,
              "txn: second RANDOM submits after the first completed");
        {
            const unsigned char err[] = { 0xFF, 6 };
            fx_push(&f, COGS_AQ_ERROR, err, sizeof err);
        }
        check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_ERROR &&
              ev.card_err == 6 && aq.card_err == 6 &&
              cogs_aq_random_parse(cogs_aq_payload(&aq), ev.len, out, 4) == -1,
              "txn: ERROR carries the card code and fails the read");
        check(aq.state == COGS_AQ_FAILED, "txn: ERROR leaves FAILED");
    }

    /* The deadline: a card that never answers produces one TIMEOUT. */
    {
        unsigned char req[1];
        int rlen = cogs_aq_random_build(4, req, sizeof req);

        cogs_aq_close(&aq);
        memset(&f, 0, sizeof f);
        check(cogs_aq_open(&aq, &XPORT, &f) == 0, "txn: reopen after ERROR");
        check(cogs_aq_submit(&aq, COGS_RANDOM_OP, COGS_RANDOM_REPLY,
                             req, (unsigned)rlen, 100) == 0,
              "txn: RANDOM submit with a 100 ms deadline");
        f.clock += 200;
        check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_TIMEOUT,
              "txn: the deadline yields exactly one TIMEOUT");
        check(aq.state == COGS_AQ_FAILED && cogs_aq_poll(&aq, &ev) == 0,
              "txn: after the timeout the session is FAILED and quiet");
    }

    cogs_aq_close(&aq);

    /* Absent card and a second owner: the two fail-closed fallbacks. */
    {
        static struct cogs_aq a2;
        static struct fake f2;

        memset(&a2, 0, sizeof a2);
        memset(&f2, 0, sizeof f2);
        f2.lease_err = ENODEV;
        check(cogs_aq_open(&a2, &XPORT, &f2) == -1 && errno == ENODEV,
              "absent: open fails ENODEV");
        f2.lease_err = EBUSY;
        check(cogs_aq_open(&a2, &XPORT, &f2) == -1 && errno == EBUSY,
              "busy: a second owner fails EBUSY");
        f2.lease_err = 0;
        f2.lease = 1;
        check(cogs_aq_open(&a2, &XPORT, &f2) == -1 && errno == EBUSY,
              "busy: a held lease fails EBUSY");
    }
}

/* ---- cogs_aq_time_once (A2-1426, timesync --cogs) ------------------------
 * The owned-service wall-clock helper: TIME ($05) first, else PREFS ($06)
 * tz + LOCALTIME ($0F), closing the lease on every path. The epoch pins
 * are the A2-1360 fixup: LOCALTIME counts from 1904 (2082844800), never
 * from 1900 (the RFC 868 constant 2208988800). */

static void put_le32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static void test_time_once(void)
{
    static struct cogs_aq aq;
    static struct fake f;
    unsigned long out = 0, u = 0;
    int tz = 0;
    unsigned char p[8];

    /* Epoch constants: 1904, not 1900. */
    check(COGS_EPOCH_1904 == 2082844800UL &&
          COGS_EPOCH_1904 != 2208988800UL &&
          2208988800UL - COGS_EPOCH_1904 == 126144000UL,
          "time: COGS_EPOCH_1904 is 2082844800, not the RFC 868 2208988800");
    check(cogs_aq_time_worthwhile(1) == 1 && cogs_aq_time_worthwhile(0) == 0,
          "time: hwcap gate is exact");

    /* TIME parse: LE Unix seconds; zero (no NTP yet) and short are EIO. */
    put_le32(p, 1767225600UL);
    check(cogs_aq_time_parse(p, 4, &u) == 0 && u == 1767225600UL,
          "time: $85 payload parses as LE Unix seconds");
    put_le32(p, 0);
    check(cogs_aq_time_parse(p, 4, &u) == -1 && errno == EIO,
          "time: zero TIME is refused (no NTP clock yet)");
    check(cogs_aq_time_parse(p, 3, &u) == -1 && errno == EIO,
          "time: a short TIME reply is EIO");

    /* LOCALTIME epoch math: secs1904 - 2082844800 - tz*60 = UTC. */
    p[0] = 1; p[1] = 0;
    put_le32(p + 2, COGS_EPOCH_1904 + 1767225600UL);
    check(cogs_aq_localtime_parse(p, 6, 0, &u) == 0 && u == 1767225600UL,
          "time: LOCALTIME at tz 0 is 2026-01-01 UTC via the 1904 epoch");
    check(cogs_aq_localtime_parse(p, 6, 60, &u) == 0 && u == 1767225600UL - 3600UL,
          "time: LOCALTIME subtracts a positive tz offset");
    check(cogs_aq_localtime_parse(p, 6, -300, &u) == 0 && u == 1767225600UL + 18000UL,
          "time: LOCALTIME adds a negative tz offset");
    put_le32(p + 2, COGS_EPOCH_1904 - 1UL);
    check(cogs_aq_localtime_parse(p, 6, 0, &u) == -1 && errno == EIO,
          "time: a pre-1970 LOCALTIME count is refused");
    p[0] = 0;
    put_le32(p + 2, COGS_EPOCH_1904 + 1767225600UL);
    check(cogs_aq_localtime_parse(p, 6, 0, &u) == -1,
          "time: LOCALTIME valid=0 is refused");
    check(cogs_aq_localtime_parse(p, 5, 0, &u) == -1 && errno == EIO,
          "time: a short LOCALTIME reply is EIO");

    /* PREFS tz: result byte, then blob; minutes at payload 3..4. */
    {
        const unsigned char prefs[] = { 0, 0, 0, 0xD4, 0xFE }; /* -300 */
        check(cogs_aq_prefs_tz_parse(prefs, sizeof prefs, &tz) == 0 && tz == -300,
              "time: PREFS tz parses signed minutes at payload 3..4");
    }
    {
        const unsigned char prefs[] = { 1, 0, 0, 0, 0 };
        check(cogs_aq_prefs_tz_parse(prefs, sizeof prefs, &tz) == -1,
              "time: a failed PREFS result is refused");
    }

    /* TIME success: one $05 submit, lease released on close. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    sha_fake = &f;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time-once: session opens");
    put_le32(p, 1767225600UL);
    fx_push(&f, COGS_TIME_REPLY, p, 4);
    check(cogs_aq_time_once(&aq, &out, 1000, NULL) == 0 && out == 1767225600UL,
          "time-once: $85 reply fills the Unix time");
    check(f.sn == 1 && f.sent[0].op == COGS_TIME_OP && f.sent[0].len == 0,
          "time-once: one payload-free $05 frame");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time-once: success closes the session and releases the lease");

    /* TIME says no clock yet: PREFS tz + LOCALTIME carries the day. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time-once: fallback session opens");
    put_le32(p, 0);
    fx_push(&f, COGS_TIME_REPLY, p, 4);
    {
        const unsigned char prefs[] = { 0, 0, 0, 0xD4, 0xFE }; /* -300 */
        fx_push(&f, COGS_PREFS_REPLY, prefs, sizeof prefs);
    }
    p[0] = 1; p[1] = 0;
    /* local = UTC + tz = 1767225600 - 18000, counted from 1904. */
    put_le32(p + 2, COGS_EPOCH_1904 + 1767225600UL - 18000UL);
    fx_push(&f, COGS_LOCALTIME_REPLY, p, 6);
    check(cogs_aq_time_once(&aq, &out, 1000, NULL) == 0 && out == 1767225600UL,
          "time-once: zero TIME falls back to LOCALTIME minus the PREFS tz");
    check(f.sn == 3 && f.sent[0].op == COGS_TIME_OP &&
          f.sent[1].op == COGS_PREFS_OP && f.sent[2].op == COGS_LOCALTIME_OP,
          "time-once: fallback submits $05, $06, $0F in order");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time-once: fallback closes the session and releases the lease");

    /* Short replies at every step: EIO, no hang, lease released. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time-once: short session opens");
    fx_push(&f, COGS_TIME_REPLY, (const unsigned char *)"\x01\x02", 2);
    fx_push(&f, COGS_PREFS_REPLY, (const unsigned char *)"\x00\x00", 2);
    fx_push(&f, COGS_LOCALTIME_REPLY, (const unsigned char *)"\x01\x00\x01", 3);
    check(cogs_aq_time_once(&aq, &out, 1000, NULL) == -1 && errno == EIO,
          "time-once: short replies are EIO (clean fallback, no hang)");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time-once: short-reply failure closes the session");

    /* ERROR $93 at every step: ENODEV (the absent-card fallback cue). */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time-once: error session opens");
    {
        const unsigned char err[] = { 0xFF, 6 };
        fx_push(&f, COGS_AQ_ERROR, err, sizeof err);
        fx_push(&f, COGS_AQ_ERROR, err, sizeof err);
        fx_push(&f, COGS_AQ_ERROR, err, sizeof err);
    }
    check(cogs_aq_time_once(&aq, &out, 1000, NULL) == -1 && errno == ENODEV,
          "time-once: ERROR at every step is ENODEV");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time-once: ERROR closes the session");

    /* The deadline: a silent card is ETIMEDOUT and releases the lease. */
    memset(&aq, 0, sizeof aq);
    memset(&f, 0, sizeof f);
    sha_fake = &f;
    check(cogs_aq_open(&aq, &XPORT, &f) == 0, "time-once: silent session opens");
    check(cogs_aq_time_once(&aq, &out, 10, sha_tick) == -1 && errno == ETIMEDOUT,
          "time-once: a silent card is ETIMEDOUT");
    check(aq.state == COGS_AQ_CLOSED && f.lease == 0 && f.acq == f.rel,
          "time-once: deadline closes the session");
}

int main(void)
{
    test_resolve();
    test_random();
    test_random_once();
    test_time_once();
    test_hash();
    test_time_once();
    test_resolve_once();
    test_hash_short_reply();
    test_sha256sum();
    test_transactions();
    printf("cogs_callers_host_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

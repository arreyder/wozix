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
    return 0;
}

static void fx_release(void *ctx) { ((struct fake *)ctx)->lease = 0; }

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
    check(cogs_aq_hash_worthwhile(1, COGS_HASH_MAX) == 1 &&
          cogs_aq_hash_worthwhile(1, COGS_HASH_MAX + 1) == 0 &&
          cogs_aq_hash_worthwhile(0, 10) == 0,
          "hash: only a proven CoGS and one frame's worth qualify");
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

int main(void)
{
    test_resolve();
    test_random();
    test_hash();
    test_transactions();
    printf("cogs_callers_host_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

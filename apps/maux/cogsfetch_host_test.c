/* Host frame-fixture oracle for /bin/cogsfetch and the owned-service
 * callers (A2-1390 Phase C).
 *
 * A fake card FIFO (scripted DATA $91 / HTTP_DONE $95 / ERROR $93 / $B2
 * frames plus a fake clock) stands in for the A2CoGS behind the cogs_aq
 * state machine, so the exact submit/poll contract the guest tool links
 * is exercised on the host: valid HTTPS body, --json RETAIN + JSON_GET
 * extraction across chunks, TLS/cert ERROR, redirect with an empty body,
 * CoGS-absent ENODEV, busy lease, and the deadline. The HASH $30 helper
 * framing and the timesync TIME/LOCALTIME selection ride along, since
 * they share this fixture.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include \
 *       sdk/maux/common/cogs_async.c cogsfetch_host_test.c -o t
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <cogs.h>

#include "cogsfetch_core.h"
#include "cogs_time.h"

int _errno;                     /* host stand-in for the SDK errno cell */

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond)
        printf("ok: %s\n", what);
    else {
        ++fails;
        printf("FAIL: %s\n", what);
    }
}

/* ---- a fake card FIFO ---------------------------------------------------- */

#define QMAX 10
#define SMAX 4

struct frame {
    unsigned char op;
    unsigned char payload[COGS_AQ_FRAME_MAX];
    unsigned len;
};

struct fake {
    int lease;
    int lease_err;
    int advance_clock_on_empty;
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

static void fx_release(void *ctx)
{
    ((struct fake *)ctx)->lease = 0;
}

static int fx_send(void *ctx, const unsigned char *frame, unsigned len)
{
    struct fake *f = (struct fake *)ctx;
    struct frame *s;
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
    unsigned n;

    if (!f->qn) {
        if (f->advance_clock_on_empty)
            f->clock += 1000;
        return 0;
    }
    r = &f->q[f->qh];
    *op = r->op;
    n = r->len < cap ? r->len : cap;
    memcpy(payload, r->payload, n);
    *len = n;                   /* the caller sees what fit, like the port */
    f->qh = (f->qh + 1) % QMAX;
    f->qn--;
    return 1;
}

static unsigned long fx_now(void *ctx)
{
    return ((struct fake *)ctx)->clock;
}

static const struct cogs_aq_xport FX = {
    fx_acquire, fx_release, fx_send, fx_recv, fx_now
};

static void push(struct fake *f, unsigned char op,
                 const unsigned char *payload, unsigned len)
{
    struct frame *r = &f->q[(f->qh + f->qn) % QMAX];
    r->op = op;
    memcpy(r->payload, payload, len);
    r->len = len;
    f->qn++;
}

static void push_data(struct fake *f, const char *bytes)
{
    unsigned char p[64];
    unsigned n = (unsigned)strlen(bytes);
    p[0] = 0;                   /* sock 0 */
    memcpy(p + 1, bytes, n);
    push(f, COGS_AQ_DATA, p, n + 1);
}

static void push_httpdone(struct fake *f, unsigned status, unsigned long total)
{
    unsigned char p[7];
    p[0] = 0;
    p[1] = (unsigned char)status;
    p[2] = (unsigned char)(status >> 8);
    p[3] = (unsigned char)total;
    p[4] = (unsigned char)(total >> 8);
    p[5] = (unsigned char)(total >> 16);
    p[6] = (unsigned char)(total >> 24);
    push(f, COGS_AQ_HTTP_DONE, p, sizeof p);
}

static void push_error(struct fake *f, unsigned char code, const char *msg)
{
    unsigned char p[40];
    unsigned n = (unsigned)strlen(msg);
    p[0] = 0;
    p[1] = code;
    p[2] = (unsigned char)n;
    memcpy(p + 3, msg, n);
    push(f, COGS_AQ_ERROR, p, 3 + n);
}

static void push_json_chunk(struct fake *f, int result, unsigned value_len,
                            const char *bytes)
{
    unsigned char p[64];
    unsigned n = (unsigned)strlen(bytes);
    p[0] = (unsigned char)result;
    p[1] = (unsigned char)value_len;
    p[2] = (unsigned char)(value_len >> 8);
    memcpy(p + 3, bytes, n);
    push(f, COGSFETCH_REPLY_JSON, p, 3 + n);
}

/* ---- the guest drive loop, mirrored ------------------------------------- */

/* Run one HTTP transaction: 0 = HTTP_DONE (status/total set, body bytes in
 * out), 1 = card ERROR (code in *card_err), -1 = timeout/transport. */
static int run_http(struct cogs_aq *aq, char *out, unsigned cap,
                    unsigned *status, unsigned long *total, int *card_err)
{
    struct cogs_aq_event ev;
    unsigned nout = 0;
    int guard = 100;

    while (guard-- > 0) {
        int r = cogs_aq_poll(aq, &ev);
        if (r < 0)
            return -1;
        if (r == 0)
            continue;
        if (ev.kind == COGS_AQ_DATA) {
            const unsigned char *body;
            unsigned blen;
            if (cogsfetch_data_parse(cogs_aq_payload(aq), ev.len,
                                     NULL, &body, &blen) == 0 &&
                nout + blen < cap) {
                memcpy(out + nout, body, blen);
                nout += blen;
                out[nout] = '\0';
            }
        } else if (ev.kind == COGS_AQ_HTTP_DONE) {
            return cogsfetch_httpdone_parse(cogs_aq_payload(aq), ev.len,
                                            NULL, status, total) == 0
                       ? 0
                       : -1;
        } else if (ev.kind == COGS_AQ_ERROR) {
            *card_err = ev.card_err;
            return 1;
        } else if (ev.kind == COGS_AQ_TIMEOUT) {
            return -1;
        }
    }
    return -1;
}

static int run_json(struct cogs_aq *aq, struct cogsfetch_json_acc *acc,
                    char *out, unsigned cap)
{
    struct cogs_aq_event ev;
    unsigned nout = 0;
    int guard = 100;

    while (guard-- > 0) {
        int r = cogs_aq_poll(aq, &ev);
        if (r < 0)
            return -1;
        if (r == 0)
            continue;
        if (ev.kind == COGSFETCH_REPLY_JSON) {
            int result;
            unsigned vlen, clen;
            const unsigned char *chunk;
            if (cogsfetch_json_chunk(cogs_aq_payload(aq), ev.len, &result,
                                     &vlen, &chunk, &clen) != 0 ||
                cogsfetch_json_acc_feed(acc, result, vlen, clen) != 0)
                return -1;
            if (result == 0 && nout + clen < cap) {
                memcpy(out + nout, chunk, clen);
                nout += clen;
                out[nout] = '\0';
            }
            if (cogsfetch_json_acc_done(acc))
                return 0;
            if (result != 0)
                return 1;
        } else if (ev.kind == COGS_AQ_ERROR) {
            return 1;
        } else if (ev.kind == COGS_AQ_TIMEOUT) {
            return -1;
        }
    }
    return -1;
}

/* ---- cases ---------------------------------------------------------------- */

static void test_builders(void)
{
    unsigned char buf[512];
    int n;

    check(cogsfetch_url_ok("https://example.com/x"), "https URL accepted");
    check(!cogsfetch_url_ok("http://example.com/x"),
          "plain http URL refused (that is httpget's W5100 path)");
    check(!cogsfetch_url_ok("https://"), "bare https:// refused");
    check(!cogsfetch_url_ok(NULL), "NULL URL refused");

    n = cogsfetch_http_build("https://example.com/a", COGSFETCH_HTTP_STREAM,
                             buf, sizeof buf);
    check(n == 2 + 1 + 3 + 1 + 21 + 2 + 2 && buf[0] == 0 &&
          buf[1] == COGSFETCH_HTTP_STREAM && buf[2] == 3 &&
          memcmp(buf + 3, "GET", 3) == 0 && buf[6] == 21 &&
          memcmp(buf + 7, "https://example.com/a", 21) == 0 &&
          buf[28] == 0 && buf[31] == 0,
          "HTTP build: sock/flags/GET/absolute URL/zero lens");
    check(cogsfetch_http_build("", 0, buf, sizeof buf) == -1,
          "HTTP build: empty URL refused");
    check(cogsfetch_http_build("https://example.com/a", 0, buf, 10) == -1,
          "HTTP build: short buffer refused");

    n = cogsfetch_jsonget_build("a.b[0].c", buf, sizeof buf);
    check(n == 2 + 8 && buf[0] == 0 && buf[1] == 8 &&
          memcmp(buf + 2, "a.b[0].c", 8) == 0,
          "JSON_GET build: sock + dotted path");
    n = cogsfetch_jsonget_build("", buf, sizeof buf);
    check(n == 2 && buf[1] == 0, "JSON_GET build: empty path is the root");
}

static void test_valid_body(void)
{
    struct fake f;
    struct cogs_aq aq;
    char body[64] = "";
    unsigned status = 0;
    unsigned long total = 0;
    int err = -1, req[512];
    unsigned char rbuf[512];
    int n;

    memset(&f, 0, sizeof f);
    memset(&aq, 0, sizeof aq);
    push_data(&f, "hello ");
    push_data(&f, "world");
    push_httpdone(&f, 200, 11);
    check(cogs_aq_open(&aq, &FX, &f) == 0, "valid body: lease taken");
    n = cogsfetch_http_build("https://example.com/x",
                             COGSFETCH_HTTP_STREAM, rbuf, sizeof rbuf);
    check(cogs_aq_submit(&aq, COGSFETCH_OP_HTTP, COGS_AQ_HTTP_DONE,
                         rbuf, (unsigned)n, 60000) == 0,
          "valid body: HTTP submitted");
    (void)req;
    check(run_http(&aq, body, sizeof body, &status, &total, &err) == 0 &&
          status == 200 && total == 11 && strcmp(body, "hello world") == 0,
          "valid body: DATA events reassembled, HTTP_DONE 200/11");
    check(f.sn == 1 && f.sent[0].op == COGSFETCH_OP_HTTP &&
          f.sent[0].len == (unsigned)n,
          "valid body: exactly the built HTTP frame was sent");
    cogs_aq_close(&aq);
}

static void test_json(void)
{
    struct fake f;
    struct cogs_aq aq;
    struct cogsfetch_json_acc acc;
    char val[64] = "";
    unsigned status = 0;
    unsigned long total = 0;
    int err = -1;
    unsigned char rbuf[512];
    int n;

    memset(&f, 0, sizeof f);
    memset(&aq, 0, sizeof aq);
    push_httpdone(&f, 200, 42);         /* RETAIN: no DATA events */
    check(cogs_aq_open(&aq, &FX, &f) == 0, "json: lease taken");
    n = cogsfetch_http_build("https://example.com/j",
                             COGSFETCH_HTTP_RETAIN, rbuf, sizeof rbuf);
    check(cogs_aq_submit(&aq, COGSFETCH_OP_HTTP, COGS_AQ_HTTP_DONE,
                         rbuf, (unsigned)n, 60000) == 0 &&
          run_http(&aq, val, sizeof val, &status, &total, &err) == 0 &&
          status == 200,
          "json: RETAINed GET completes with HTTP_DONE only");
    check(f.sent[0].payload[1] == COGSFETCH_HTTP_RETAIN,
          "json: request carried the RETAIN flag");
    push_json_chunk(&f, 0, 5, "ab");
    push_json_chunk(&f, 0, 5, "cde");
    cogsfetch_json_acc_init(&acc);
    n = cogsfetch_jsonget_build("a.b", rbuf, sizeof rbuf);
    check(cogs_aq_submit(&aq, COGSFETCH_OP_JSON_GET, COGSFETCH_REPLY_JSON,
                         rbuf, (unsigned)n, 10000) == 0 &&
          run_json(&aq, &acc, val, sizeof val) == 0 &&
          strcmp(val, "abcde") == 0 && acc.have == 5,
          "json: value reassembled across $B2 chunks");
    push_json_chunk(&f, 14, 0, "");
    cogsfetch_json_acc_init(&acc);
    check(cogs_aq_submit(&aq, COGSFETCH_OP_JSON_GET, COGSFETCH_REPLY_JSON,
                         rbuf, (unsigned)n, 10000) == 0 &&
          run_json(&aq, &acc, val, sizeof val) == 1 && acc.result == 14,
          "json: JSON_NOPATH (14) reported, not a silent empty value");
    cogs_aq_close(&aq);
}

static void test_cert_error(void)
{
    struct fake f;
    struct cogs_aq aq;
    char body[16] = "";
    unsigned status = 0;
    unsigned long total = 0;
    int err = -1;
    unsigned char rbuf[512];
    int n;

    memset(&f, 0, sizeof f);
    memset(&aq, 0, sizeof aq);
    push_error(&f, 6, "certificate verify failed");  /* Appendix A: 6 */
    check(cogs_aq_open(&aq, &FX, &f) == 0, "cert error: lease taken");
    n = cogsfetch_http_build("https://bad.example/",
                             COGSFETCH_HTTP_STREAM, rbuf, sizeof rbuf);
    check(cogs_aq_submit(&aq, COGSFETCH_OP_HTTP, COGS_AQ_HTTP_DONE,
                         rbuf, (unsigned)n, 60000) == 0 &&
          run_http(&aq, body, sizeof body, &status, &total, &err) == 1 &&
          err == 6,
          "cert error: ERROR $93 ends the fetch with the card's code 6");
    cogs_aq_close(&aq);
}

static void test_redirect_empty(void)
{
    struct fake f;
    struct cogs_aq aq;
    char body[16] = "";
    unsigned status = 0;
    unsigned long total = 99;
    int err = -1;
    unsigned char rbuf[512];
    int n;

    memset(&f, 0, sizeof f);
    memset(&aq, 0, sizeof aq);
    push_httpdone(&f, 302, 0);
    check(cogs_aq_open(&aq, &FX, &f) == 0, "redirect: lease taken");
    n = cogsfetch_http_build("https://example.com/old",
                             COGSFETCH_HTTP_STREAM, rbuf, sizeof rbuf);
    check(cogs_aq_submit(&aq, COGSFETCH_OP_HTTP, COGS_AQ_HTTP_DONE,
                         rbuf, (unsigned)n, 60000) == 0 &&
          run_http(&aq, body, sizeof body, &status, &total, &err) == 0 &&
          status == 302 && total == 0 && body[0] == '\0',
          "redirect/empty: HTTP_DONE 302 with a zero-length body");
    cogs_aq_close(&aq);
}

static void test_absent_and_busy(void)
{
    struct fake f;
    struct cogs_aq aq, aq2;

    memset(&f, 0, sizeof f);
    memset(&aq, 0, sizeof aq);
    memset(&aq2, 0, sizeof aq2);
    f.lease_err = ENODEV;
    check(cogs_aq_open(&aq, &FX, &f) == -1 && errno == ENODEV,
          "absent: open is ENODEV (the documented 65C02 fallback cue)");
    f.lease_err = 0;
    check(cogs_aq_open(&aq, &FX, &f) == 0, "busy: first owner leases");
    check(cogs_aq_open(&aq2, &FX, &f) == -1 && errno == EBUSY,
          "busy: second owner is EBUSY");
    cogs_aq_close(&aq);
    check(cogs_aq_open(&aq2, &FX, &f) == 0,
          "busy: lease frees on close");
    cogs_aq_close(&aq2);
}

static void test_timeout(void)
{
    struct fake f;
    struct cogs_aq aq;
    char body[16] = "";
    unsigned status = 0;
    unsigned long total = 0;
    int err = -1;
    unsigned char rbuf[512];
    int n;

    memset(&f, 0, sizeof f);
    memset(&aq, 0, sizeof aq);
    f.advance_clock_on_empty = 1;       /* each empty poll costs 1 s */
    check(cogs_aq_open(&aq, &FX, &f) == 0, "timeout: lease taken");
    n = cogsfetch_http_build("https://example.com/slow",
                             COGSFETCH_HTTP_STREAM, rbuf, sizeof rbuf);
    check(cogs_aq_submit(&aq, COGSFETCH_OP_HTTP, COGS_AQ_HTTP_DONE,
                         rbuf, (unsigned)n, 3000) == 0 &&
          run_http(&aq, body, sizeof body, &status, &total, &err) == -1,
          "timeout: the deadline ends a silent fetch exactly once");
    cogs_aq_close(&aq);
}

static void test_hash_and_clock(void)
{
    unsigned char req[300], digest[32];
    unsigned char reply[32];
    unsigned i;
    static const unsigned char abc_time[4] = { 0x00, 0xC9, 0xDF, 0x65 };
    unsigned long u;

    check(cogs_aq_hash_worthwhile(1, COGS_HASH_AQ_MAX),
          "hash: card offered at the service cap");
    check(!cogs_aq_hash_worthwhile(1, 2046),
          "hash: over one frame stays on the 65C02");
    check(!cogs_aq_hash_worthwhile(0, 10),
          "hash: no CoGS in the hw map stays on the 65C02");
    check(cogs_aq_hash_build((const unsigned char *)"abc", 3,
                             req, sizeof req) == 6 &&
          req[0] == 0 && req[1] == 3 && req[2] == 0 &&
          memcmp(req + 3, "abc", 3) == 0,
          "hash: HASH request is algo + LE16 len + data");
    check(cogs_aq_hash_build((const unsigned char *)"abc", 2046,
                             req, sizeof req) == -1,
          "hash: oversize input refused by the builder");
    for (i = 0; i < 32; i++)
        reply[i] = (unsigned char)i;
    check(cogs_aq_hash_digest(reply, 32, digest) == 0 &&
          digest[31] == 31,
          "hash: a full $B0 digest is accepted verbatim");
    check(cogs_aq_hash_digest(reply, 31, digest) == -1,
          "hash: a short $B0 reply is refused");

    /* timesync --cogs selection rides cogs_time.h (epoch already 1904). */
    check(COGS_EPOCH_1904 == 2082844800UL,
          "clock: the 1904 epoch constant is 2082844800");
    check(cogs_time_payload(abc_time, 4, &u) == 0 && u == 1709164800UL,
          "clock: TIME payload decodes LE Unix seconds");
    check(cogs_choose_time(NULL, 0, NULL, 0, 0, &u) == -1,
          "clock: no usable source is the clean no-clock case");
}

int main(void)
{
    test_builders();
    test_valid_body();
    test_json();
    test_cert_error();
    test_redirect_empty();
    test_absent_and_busy();
    test_timeout();
    test_hash_and_clock();
    printf("cogsfetch_host_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

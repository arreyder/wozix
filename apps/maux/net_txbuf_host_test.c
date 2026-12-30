/* Host test for sdk/maux/common/net_txbuf.c with a mock net_write sink.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I sdk/maux/include \
 *     -o /tmp/net_txbuf_host_test apps/maux/net_txbuf_host_test.c \
 *     sdk/maux/common/net_txbuf.c && /tmp/net_txbuf_host_test
 *
 * The mock records the call count and per-call lengths, and can return short
 * (partial) or negative (error) results to exercise the drain loop.
 */
#include <stdio.h>
#include <string.h>

#include <net_txbuf.h>

static int failures;
static void check(int cond, const char *what)
{
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++failures;
    }
}

/* ---- mock net_write ------------------------------------------------------ */
static int mw_calls, mw_bytes, mw_short, mw_fail, mw_zero_once;
static int mw_len[128];

int net_write(const void *buf, unsigned n)
{
    unsigned take = n;
    (void)buf;
    if (mw_short && take > (unsigned)mw_short)
        take = (unsigned)mw_short;
    if (mw_calls < 128)
        mw_len[mw_calls] = (int)take;
    ++mw_calls;                     /* count the attempt, even on failure */
    if (mw_fail)
        return -1;
    if (mw_zero_once) {
        mw_zero_once = 0;
        return 0;
    }
    mw_bytes += (int)take;
    return (int)take;
}

static void reset(int shortw)
{
    mw_calls = mw_bytes = mw_fail = mw_zero_once = 0;
    mw_short = shortw;
    memset(mw_len, 0, sizeof mw_len);
}

int main(void)
{
    struct net_txbuf b;
    unsigned char store[NET_MAX_PAYLOAD];
    unsigned char big[500];
    int i;

    for (i = 0; i < 500; ++i)
        big[i] = (unsigned char)i;

    /* 1. 64 x 1-byte writes coalesce into ONE net_write on flush. */
    reset(0);
    check(net_txbuf_init(&b, 0, store, sizeof store) == 0, "init");
    for (i = 0; i < 64; ++i)
        check(net_txbuf_putc(&b, (unsigned char)('A' + (i % 26))) == 0, "putc ok");
    check(mw_calls == 0 && b.len == 64, "64 bytes buffered, no net_write yet");
    check(net_txbuf_flush(&b) == 0, "flush ok");
    check(mw_calls == 1 && mw_bytes == 64 && b.len == 0, "64x putc -> 1 net_write of 64");

    /* 2a. Exactly cap -> one 192 call, nothing left. */
    reset(0);
    net_txbuf_init(&b, 0, store, sizeof store);
    check(net_txbuf_write(&b, big, 192) == 0, "write 192");
    check(mw_calls == 1 && mw_len[0] == 192 && b.len == 0, "192 -> one full frame");
    check(net_txbuf_flush(&b) == 0 && mw_calls == 1, "flush after exact frame is a no-op");

    /* 2b. 193 -> 192 + 1. */
    reset(0);
    net_txbuf_init(&b, 0, store, sizeof store);
    net_txbuf_write(&b, big, 193);
    check(mw_calls == 1 && mw_len[0] == 192 && b.len == 1, "193 -> first 192 flushed, 1 buffered");
    net_txbuf_flush(&b);
    check(mw_calls == 2 && mw_len[0] == 192 && mw_len[1] == 1 && mw_bytes == 193,
          "193 -> 192 + 1");

    /* 2c. 500 -> 192 + 192 + 116 (write flushes two, flush sends the tail). */
    reset(0);
    net_txbuf_init(&b, 0, store, sizeof store);
    net_txbuf_write(&b, big, 500);
    check(mw_calls == 2 && mw_len[0] == 192 && mw_len[1] == 192 && b.len == 116,
          "500 -> two frames flushed, 116 buffered");
    net_txbuf_flush(&b);
    check(mw_calls == 3 && mw_len[2] == 116 && mw_bytes == 500, "500 -> 192 + 192 + 116");

    /* 3. Short (partial) net_write returns drain cleanly. */
    reset(5);
    net_txbuf_init(&b, 0, store, sizeof store);
    net_txbuf_puts(&b, "0123456789");
    net_txbuf_write(&b, big, 90);           /* 100 total buffered (< cap) */
    check(b.len == 100 && mw_calls == 0, "100 bytes buffered");
    check(net_txbuf_flush(&b) == 0 && mw_bytes == 100 && b.len == 0,
          "partial writes drained to completion (100 bytes)");
    check(mw_calls == 20, "100 bytes / 5 per call = 20 calls");

    /* 4. Error propagation: net_write < 0 returns < 0, no spin, state kept. */
    reset(0);
    mw_fail = 1;
    net_txbuf_init(&b, 0, store, sizeof store);
    check(net_txbuf_write(&b, big, 250) < 0, "write returns < 0 on net_write error");
    check(mw_calls == 1, "error path made exactly one (failed) call, no loop");
    check(b.len == NET_MAX_PAYLOAD, "the flushed-but-refused 192 bytes stay buffered");
    mw_fail = 0;
    net_txbuf_flush(&b);
    check(mw_calls == 2 && mw_len[1] == 192 && b.len == 0, "retry after error drains the kept frame");

    /* 5. Empty flush is a zero-call no-op. */
    reset(0);
    net_txbuf_init(&b, 0, store, sizeof store);
    check(net_txbuf_flush(&b) == 0 && mw_calls == 0, "empty flush: 0 calls");

    /* 6. Zero-return (gateway full) stops without spinning. */
    reset(0);
    mw_zero_once = 1;
    net_txbuf_init(&b, 0, store, sizeof store);
    net_txbuf_puts(&b, "xyz");
    check(net_txbuf_flush(&b) < 0, "flush reports failure on a 0-byte net_write");
    check(b.len == 3, "bytes preserved after a 0-byte net_write");

    if (failures)
        printf("net_txbuf-host-test: %d FAILURES\n", failures);
    else
        printf("net_txbuf-host-test: ALL PASS\n");
    return failures != 0;
}

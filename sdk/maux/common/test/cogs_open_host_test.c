/* Host regression test for cogs_open_default's fresh-session contract
 * (A2-1492).
 *
 * Physical defect: top -c printed "CoGS : busy (FIFO leased by another
 * process)" with no /var/run/cogs.lck present. top.c keeps its
 * struct cogs_aq on the stack uninitialized; cogs_aq_open rejects any
 * state != COGS_AQ_CLOSED with EBUSY, so stack garbage read as a false
 * lease before mkdir was ever attempted. cogs_open_default now zeroes
 * the session struct on entry (every caller closes before reopening).
 *
 * This test links the real cogs_open.c + cogs_async.c against stubs:
 * SYS_KSTAT op 3 answers ENOSYS (the presence-scan path), the port
 * bind/xport stubs hand back a fake FIFO whose acquire() models the
 * mkdir lease. A garbage-filled aq must open cleanly; a second open
 * while the lease is held must still be EBUSY.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include \
 *       cogs_async.c cogs_open.c cogs_open_host_test.c -o cogs_open_host_test
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>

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

/* ---- stubs ------------------------------------------------------------- */

static int fake_lease;                  /* 1: the mkdir lease is held */

static int fx_acquire(void *ctx)
{
    (void)ctx;
    if (fake_lease) {
        errno = EBUSY;
        return -1;
    }
    fake_lease = 1;
    return 0;
}

static void fx_release(void *ctx)
{
    (void)ctx;
    fake_lease = 0;
}

static int fx_send(void *ctx, const unsigned char *f, unsigned n)
{
    (void)ctx; (void)f; (void)n;
    return 0;
}

static int fx_recv(void *ctx, unsigned char *p, unsigned cap,
                   unsigned *len, unsigned char *op)
{
    (void)ctx; (void)p; (void)cap; (void)len; (void)op;
    return 0;
}

static unsigned long fx_now(void *ctx)
{
    (void)ctx;
    return 0;
}

int maux_kstat_hw(struct maux_kstat_hw *out)
{
    (void)out;
    errno = ENOSYS;                     /* force the presence-scan path */
    return -1;
}

int maux_hw_has(const struct maux_kstat_hw *hw, unsigned cap)
{
    (void)hw; (void)cap;
    return 0;
}

int maux_hw_slot_of(const struct maux_kstat_hw *hw, unsigned cls)
{
    (void)hw; (void)cls;
    return 0;
}

int cogs_port_bind(struct cogs_port *p, unsigned char slot)
{
    if (!p || slot < 1 || slot > 7) {
        errno = EINVAL;
        return -1;
    }
    p->slot = slot;                     /* slot 6 (first scanned) answers */
    p->clean = 0;
    return slot == 6 ? 0 : (errno = ENODEV, -1);
}

static const struct cogs_aq_xport fx_xport = {
    fx_acquire, fx_release, fx_send, fx_recv, fx_now
};

const struct cogs_aq_xport *cogs_port_xport_default(void)
{
    return &fx_xport;
}

int cogs_port_xport(struct cogs_aq_xport *x, struct cogs_port *p)
{
    if (!x || !p) {
        errno = EINVAL;
        return -1;
    }
    *x = fx_xport;
    return 0;
}

/* ---- cases ------------------------------------------------------------- */

/* A2-1499: open from a frame that returns before the session is used, then
 * clobber that frame's stack. The xport must outlive the opener's frame. */
static int open_in_sibling_frame(struct cogs_aq *aq, struct cogs_port *port)
{
    return cogs_open_default(aq, port, 0);
}

static void clobber_stack(void)
{
    volatile unsigned char buf[768];
    unsigned i;

    for (i = 0; i < sizeof buf; ++i)
        buf[i] = (unsigned char)(i * 31u + 7u);
}

int main(void)
{
    struct cogs_aq aq;
    struct cogs_port port;

    /* The physical case: a stack aq full of garbage (state=0xFF). */
    memset(&aq, 0xFF, sizeof aq);
    memset(&port, 0xFF, sizeof port);
    check(cogs_open_default(&aq, &port, 0) == 0,
          "garbage-filled stack aq opens (no false EBUSY)");
    check(aq.state == COGS_AQ_IDLE, "session is IDLE after open");
    check(fake_lease == 1, "lease taken");
    cogs_aq_close(&aq);
    check(fake_lease == 0, "lease released on close");

    /* Reopen after close still works (top's per-frame open/close). */
    memset(&aq, 0xFF, sizeof aq);
    check(cogs_open_default(&aq, &port, 0) == 0, "reopen after close works");
    cogs_aq_close(&aq);

    /* A second opener while the lease is held is still EBUSY. */
    {
        struct cogs_aq aq2;
        struct cogs_port port2;

        memset(&aq, 0, sizeof aq);
        memset(&port, 0, sizeof port);
        memset(&aq2, 0, sizeof aq2);
        memset(&port2, 0, sizeof port2);
        check(cogs_open_default(&aq, &port, 0) == 0, "first opener leases");
        check(cogs_open_default(&aq2, &port2, 0) == -1 && errno == EBUSY,
              "second opener while leased is EBUSY");
        cogs_aq_close(&aq);
    }

    /* A2-1499: the xport must outlive the frame that opened the session.
     * cogs_open_default() used to hand cogs_aq_open() the address of a
     * stack copy; the poll and close below then read the popped frame
     * (ASan stack-use-after-return with detect_stack_use_after_return=1). */
    {
        struct cogs_aq_event ev;

        memset(&aq, 0, sizeof aq);
        memset(&port, 0, sizeof port);
        check(open_in_sibling_frame(&aq, &port) == 0,
              "open in a sibling frame");
        clobber_stack();
        check(cogs_aq_poll(&aq, &ev) == 0,
              "poll after the opener's frame popped");
        cogs_aq_close(&aq);
        check(fake_lease == 0,
              "close after the opener's frame popped releases");
    }

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}

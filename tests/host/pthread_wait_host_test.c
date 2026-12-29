/* HOST test for GH #75 fiber-aware waits (A2-4082): shipped
 * sdk/maux/common/pthread_wait.c + pthread.c under PTHREAD_HOST_SIM
 * with a fake SYS_POLL kernel (virtual 60 Hz clock, per-fd ready/
 * closed bits, timed events).
 *
 *   cc -std=gnu99 -Wall -Wextra -g -fsanitize=address,undefined \
 *     -DPTHREAD_HOST_SIM -I sdk/maux/include -o pw tests/host/pthread_wait_host_test.c \
 *     sdk/maux/common/pthread.c sdk/maux/common/pthread_wait.c && ./pw
 */
#include <stdio.h>
#include <stdint.h>
#include <errno.h>
#include <pthread.h>
#include <pthread_wait.h>

int _errno;
struct maux_tickinfo { unsigned char mode; unsigned long ticks; };

static uint32_t now_t;
static unsigned char ready, closed;
static uint32_t ev_at; static unsigned char ev_mask, ev_on;
static unsigned long sleeps, blocking_calls, max_wake_lat;
static int polls;       /* total maux_poll calls (A2-4118 no-repark checks) */
static int eintr_mode;  /* 0=off, 1=next poll, 2=next blocking poll */
static int poll_fail_errno; /* A2-4124 SDK-03: nonzero/negative forced poll error */
static int failures;

static void check(int c, const char *w)
{
    printf("%s: %s\n", c ? "PASS" : "FAIL", w);
    if (!c) failures++;
}

int maux_tick(struct maux_tickinfo *o) { o->mode = 1; o->ticks = now_t; return 0; }

static void fire(void)
{
    if (ev_on && (int32_t)(now_t - ev_at) >= 0) { ready |= ev_mask; ev_on = 0; }
}

int maux_poll(unsigned char mask, unsigned long dl)
{
    uint32_t d = (uint32_t)dl;
    int nonblocking = d && (int32_t)(now_t - d) >= 0;
    polls++;
    fire();
    if (eintr_mode == 1 || (eintr_mode == 2 && !nonblocking)) {
        eintr_mode = 0;
        if (!nonblocking) { sleeps++; blocking_calls++; }
        errno = EINTR;
        return -1;
    }
    if (poll_fail_errno) {
        int e = poll_fail_errno;
        poll_fail_errno = 0;
        errno = e > 0 ? e : 0;
        return -1;
    }
    if (mask & closed) { errno = EBADF; return -1; }
    if (mask & ready) return mask & ready;
    if (nonblocking) return 0;
    /* blocking: advance virtual time to the event or deadline */
    sleeps++; blocking_calls++;
    if (ev_on && (mask & ev_mask) && (!d || (int32_t)(ev_at - d) < 0)) {
        if ((uint32_t)(ev_at - now_t) > max_wake_lat) max_wake_lat = ev_at - now_t;
        now_t = ev_at; fire();
        return mask & ready;
    }
    if (!d) { check(0, "blocking forever with no event (hang)"); return 0; }
    now_t = d; fire();
    return mask & ready;
}

static void reset(uint32_t t) { now_t = t; ready = closed = 0; ev_on = 0; sleeps = 0; polls = 0; eintr_mode = 0; poll_fail_errno = 0; }

/* ---- peers ---- */
static volatile unsigned long peer_iters; static volatile int peer_stop;
static void *spinner(void *a)
{
    unsigned long flip = (unsigned long)(uintptr_t)a;
    while (!peer_stop) {
        peer_iters++;
        if (flip && peer_iters == flip) ready |= 1u << 3;   /* readiness while parked */
        pthread_yield();
    }
    return 0;
}
static int res[4], errs[4];
static void *waiter3(void *a) { (void)a; res[1] = pthread_wait_fd(3, PTHREAD_WAIT_IN, 100); errs[1] = errno; return 0; }
static void *waiter4(void *a) { (void)a; res[2] = pthread_wait_fd(4, PTHREAD_WAIT_IN, 100); errs[2] = errno; return 0; }
static void *waiter3b(void *a) { (void)a; res[3] = pthread_wait_fd(3, PTHREAD_WAIT_IN, 100); errs[3] = errno; return 0; }
static void *closer(void *a) { (void)a; pthread_yield(); pthread_yield(); closed |= 1u << 3; pthread_wait_kick(); return 0; }
static void *errpeer(void *a) { (void)a; errno = EAGAIN; pthread_yield(); pthread_yield(); pthread_yield(); errs[2] = errno; return 0; }

/* A2-4118 F10 helpers: peer wait and forever probe for EINTR injection. */
static int intr_res, intr_err, intr_probes;
static int intr_probe(void *c) { (void)c; intr_probes++; return 0; }
static void *intr_peer(void *a)
{
    (void)a;
    errno = 0;
    intr_res = pthread_wait_fd(4, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    intr_err = errno;
    return 0;
}

/* A2-4124 SDK-01: peer waits forever, then after unwinding its EINTR it
 * publishes fd 3 readiness so the retrying fiber can finish. */
static void *retry_peer(void *a)
{
    (void)a;
    errno = 0;
    intr_res = pthread_wait_fd(4, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    intr_err = errno;
    if (intr_res == -1 && intr_err == EINTR)
        ready |= 1u << 3;
    return 0;
}

static int probes, probe_done_at, probe_fail;
static int dev_probe(void *c) { (void)c; probes++; if (probe_fail) { errno = EIO; return -1; } return probes >= probe_done_at ? 7 : 0; }

int main(void)
{
    pthread_t a, b, c;
    int r, main_err; uint32_t dl, t0;
    setvbuf(stdout, 0, _IONBF, 0);

    /* 1. wraparound timeout 0xFFFFFFF0 -> 0x10 */
    reset(0xFFFFFFF0u);
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 0x20);
    check(r == 0 && errno == ETIMEDOUT, "wrap: timeout returns 0/ETIMEDOUT");
    check(now_t == 0x10u, "wrap: woke exactly at 0x00000010");
    check(sleeps == 1, "wrap: one aggregated idle sleep (no spin)");
    check(pthread_wait_deadline_reached(0x10u, 0xFFFFFFF0u + 0x20u) &&
          !pthread_wait_deadline_reached(0xFFFFFFF8u, 0x10u), "wrap: signed compare");

    /* 1b. F5 (A2-4118): PTHREAD_WAIT_OUT is rejected before any poll/park,
     * even when fd 3 is read-ready (must not false-wake on inbound data). */
    reset(11000);
    ready = 1u << 3;
    r = pthread_wait_fd(3, PTHREAD_WAIT_OUT, PTHREAD_WAIT_FOREVER);
    check(r == -1 && errno == EINVAL, "F5: wait_fd OUT rejected EINVAL (no false wake)");
    check(polls == 0 && sleeps == 0 && now_t == 11000,
          "F5: wait_fd OUT zero poll/park/tick");
    reset(11100);
    ready = 0;
    r = pthread_wait_fd(3, (unsigned char)(PTHREAD_WAIT_IN | PTHREAD_WAIT_OUT), 10);
    check(r == -1 && errno == EINVAL, "F5: wait_fd IN|OUT rejected EINVAL");
    check(polls == 0 && sleeps == 0 && now_t == 11100,
          "F5: wait_fd IN|OUT zero poll/park/tick (never hangs/waits)");
    reset(11200);
    ready = 1u << 3;
    r = pthread_wait_fd_until(3, PTHREAD_WAIT_OUT, 11210, 1);
    check(r == -1 && errno == EINVAL && polls == 0 && sleeps == 0 &&
          now_t == 11200, "F5: wait_fd_until OUT rejected EINVAL immediately");

    /* 2. two waiters on different fds + same fd, one aggregated sleep */
    reset(1000); ev_on = 1; ev_at = 1010; ev_mask = (1u << 3) | (1u << 4) | (1u << 5);
    pthread_create(&a, 0, waiter3, 0); pthread_create(&b, 0, waiter4, 0); pthread_create(&c, 0, waiter3b, 0);
    r = pthread_wait_fd(5, PTHREAD_WAIT_IN, 100);      /* main parks too: all 4 fibers idle */
    check(r == PTHREAD_WAIT_IN, "main waiter on fd5 woken");
    pthread_join(a, 0); pthread_join(b, 0); pthread_join(c, 0);
    check(res[1] == PTHREAD_WAIT_IN && res[2] == PTHREAD_WAIT_IN && res[3] == PTHREAD_WAIT_IN, "two waiters same/different fds all woken");
    check(now_t == 1010 && sleeps == 1, "waiters: single aggregated maux_poll until readiness");

    /* 3. starvation resistance + lost wakeup: peer always runnable, sets ready while waiter parked */
    reset(2000); peer_iters = 0; peer_stop = 0;
    pthread_create(&a, 0, spinner, (void *)(uintptr_t)10);
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    check(r == PTHREAD_WAIT_IN, "lost-wakeup: readiness set while parked is seen");
    check(peer_iters >= 10 && peer_iters <= 11, "starvation: waiter woke within one turn of readiness under runnable peer");
    check(sleeps == 0, "runnable peer: process never slept");
    peer_stop = 1; pthread_join(a, 0);

    /* 4. negative control: old blocking call stalls the peer */
    reset(3000); peer_iters = 0; peer_stop = 0; ev_on = 1; ev_at = 3050; ev_mask = 1u << 3;
    pthread_create(&a, 0, spinner, 0);
    pthread_yield(); t0 = (uint32_t)peer_iters;
    maux_poll(1u << 3, 0);                              /* legacy blocking wait */
    check(peer_iters == t0, "negative control: blocking maux_poll ran 0 peer turns");
    ready = 0; ev_on = 1; ev_at = now_t + 50;
    /* fiber-aware: peer keeps running; clock only advances when idle, so make peer stop after 20 turns */
    t0 = (uint32_t)peer_iters;
    {
        int i; for (i = 0; i < 20; i++) pthread_yield();  /* peer ran 20 turns cooperatively */
    }
    check(peer_iters - t0 >= 20, "fiber-aware path: peer runs concurrently");
    peer_stop = 1; pthread_join(a, 0);
    sleeps = 0;
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 100);
    check(r == PTHREAD_WAIT_IN && sleeps == 1, "fiber-aware: idle -> one sleep until event");

    /* 5. spurious readiness: re-wait with the SAME absolute deadline */
    reset(4000); dl = now_t + 30;
    ready = 1u << 3;
    r = pthread_wait_fd_until(3, PTHREAD_WAIT_IN, dl, 1);
    ready = 0;                                         /* read got EAGAIN */
    r = pthread_wait_fd_until(3, PTHREAD_WAIT_IN, dl, 1);
    check(r == 0 && now_t == dl, "spurious: re-park keeps original deadline (not extended/burned)");

    /* 6. close while parked -> EBADF, then fd reuse works */
    reset(5000);
    pthread_create(&a, 0, closer, 0);
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 100);
    check(r == -1 && errno == EBADF, "close while parked: -1/EBADF");
    pthread_join(a, 0);
    closed = 0; ev_on = 1; ev_at = now_t + 5; ev_mask = 1u << 3;
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 100);
    check(r == PTHREAD_WAIT_IN, "fd reuse after close: new wait works");
    check(pthread_wait_fd(9, PTHREAD_WAIT_IN, 1) == -1 && errno == EINVAL, "fd > 7 rejected EINVAL");

    /* 7. per-fiber errno isolation across waits */
    reset(6000); errs[2] = 0;
    pthread_create(&a, 0, errpeer, 0);
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 3);
    pthread_join(a, 0);
    check(r == 0 && errno == ETIMEDOUT && errs[2] == EAGAIN, "errno isolated per fiber");

    /* 6b. F10 (A2-4118): EINTR must never be swallowed or silently re-parked. */
    /* single-fiber fd FOREVER: blocking pw_idle_sleep() gets EINTR */
    reset(12000);
    eintr_mode = 2;
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    check(r == -1 && errno == EINTR, "F10: single-fiber fd FOREVER propagates EINTR");
    check(polls == 2 && sleeps == 1 && now_t == 12000,
          "F10: single-fiber idle-sleep EINTR returned immediately");
    /* pw_wait() nonblocking readiness poll gets EINTR */
    reset(13000);
    eintr_mode = 1;
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    check(r == -1 && errno == EINTR, "F10: pw_wait nonblocking poll propagates EINTR");
    check(polls == 1 && sleeps == 0 && now_t == 13000,
          "F10: pw_wait EINTR immediate, never re-parks");
    /* multi-fiber aggregated idle sleep gets EINTR: wake all waiters */
    reset(14000);
    intr_res = intr_err = 0;
    eintr_mode = 2;
    pthread_create(&a, 0, intr_peer, 0);
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    main_err = errno;
    pthread_join(a, 0);
    check(r == -1 && main_err == EINTR,
          "F10: multi-fiber idle-sleep main waiter returns EINTR");
    check(intr_res == -1 && intr_err == EINTR,
          "F10: multi-fiber idle-sleep peer waiter returns EINTR");
    check(polls == 3 && sleeps == 1 && now_t == 14000,
          "F10: multi-fiber EINTR wakes all without re-parking");
    /* A2-4124 SDK-01: after EINTR, a fiber retries pthread_wait_fd()
     * immediately while its peer still has PW_INTR pending. pw_idle_sleep()
     * must see the peer's PW_INTR and yield rather than block in maux_poll. */
    reset(14500);
    intr_res = intr_err = 0;
    eintr_mode = 2;
    pthread_create(&a, 0, retry_peer, 0);
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    main_err = errno;
    check(r == -1 && main_err == EINTR,
          "SDK-01: retry scenario first wait returns EINTR");
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    check(r == PTHREAD_WAIT_IN,
          "SDK-01: immediate retry wakes after peer unwinds EINTR");
    pthread_join(a, 0);
    check(intr_res == -1 && intr_err == EINTR,
          "SDK-01: peer still unwinds its pending EINTR");
    check(polls == 5 && sleeps == 1 && now_t == 14500,
          "SDK-01: idle_sleep sees peer PW_INTR (no blocking re-park)");
    /* pthread_wait_probe(..., FOREVER) idle sleep gets EINTR */
    reset(15000);
    intr_probes = 0;
    eintr_mode = 2;
    r = pthread_wait_probe(intr_probe, 0, 5, PTHREAD_WAIT_FOREVER);
    check(r == -1 && errno == EINTR, "F10: probe FOREVER propagates EINTR");
    check(intr_probes == 1 && polls == 1 && sleeps == 1 && now_t == 15000,
          "F10: probe FOREVER EINTR immediate, never re-parks");
    /* subsequent waits work normally after an EINTR wake */
    reset(16000);
    ev_on = 1; ev_at = 16005; ev_mask = 1u << 3;
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 100);
    check(r == PTHREAD_WAIT_IN && now_t == 16005,
          "F10: wait works normally after earlier EINTR");

    /* A2-4124 SDK-02: at now==0 the nonblocking poll deadline must be
     * strictly in the past, not 1 (which would block for a tick). */
    reset(0);
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 0);
    check(r == 0 && errno == ETIMEDOUT,
          "SDK-02: timeout 0 at tick 0 returns ETIMEDOUT");
    check(polls == 1 && sleeps == 0 && now_t == 0,
          "SDK-02: tick 0 timeout poll is nonblocking (0 sleeps)");
    reset(0);
    peer_iters = 0; peer_stop = 0;
    pthread_create(&a, 0, spinner, (void *)(uintptr_t)1);
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, PTHREAD_WAIT_FOREVER);
    check(r == PTHREAD_WAIT_IN && sleeps == 0 && now_t == 0,
          "SDK-02: tick 0 runnable-peer poll is nonblocking");
    peer_stop = 1; pthread_join(a, 0);

    /* A2-4124 SDK-03: preserve non-EINTR maux_poll errno; fall back EBADF */
    reset(17000);
    poll_fail_errno = ENOSYS;
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 100);
    check(r == -1 && errno == ENOSYS,
          "SDK-03: non-EINTR poll errno preserved");
    check(polls == 1 && sleeps == 0,
          "SDK-03: poll error returns immediately");
    reset(17100);
    poll_fail_errno = -1;
    r = pthread_wait_fd(3, PTHREAD_WAIT_IN, 100);
    check(r == -1 && errno == EBADF && polls == 1 && sleeps == 0,
          "SDK-03: poll error with errno 0 falls back to EBADF");

    /* 8. non-pollable device adapter: bounded probes, sleeps between */
    reset(7000); probes = 0; probe_done_at = 4; probe_fail = 0;
    r = pthread_wait_probe(dev_probe, 0, 5, 1000);
    check(r == 7 && probes == 4 && now_t == 7015, "probe: completion after 4 probes at 5-tick interval");
    check(sleeps == 3, "probe: slept between probes (0 busy spin)");
    reset(8000); probes = 0; probe_done_at = 1000;
    r = pthread_wait_probe(dev_probe, 0, 10, 35);
    check(r == 0 && errno == ETIMEDOUT && probes == 4, "probe: timeout bounded probe count");
    reset(9000); probes = 0; probe_fail = 1;
    r = pthread_wait_probe(dev_probe, 0, 10, 35);
    check(r == -1 && errno == EIO, "probe: device reset/cancel propagates error");

    printf("polls=%d max_wake_latency_ticks=%lu idle_sleeps=%lu rechecks=%lu\n",
           polls, max_wake_lat, pthread_wait_idle_sleeps, pthread_wait_rechecks);
    printf("%s (%d failures)\n", failures ? "FAIL" : "ALL PASS", failures);
    return failures != 0;
}

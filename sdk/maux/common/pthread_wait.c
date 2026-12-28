/* maux SDK: fiber-aware I/O readiness waits (GH #75, A2-4082).
 * See <pthread_wait.h>. Separate libmaux.a member: 0 bytes unless used.
 * HOST SIM (PTHREAD_HOST_SIM): maux_poll/maux_tick are provided by the
 * host test as a fake kernel. */
#include <stdint.h>
#include <errno.h>
#include <pthread.h>
#include <pthread_wait.h>
#ifdef PTHREAD_HOST_SIM
struct maux_tickinfo { unsigned char mode; unsigned long ticks; };
int maux_poll(unsigned char mask, unsigned long deadline);
int maux_tick(struct maux_tickinfo *out);
#else
#include <maux.h>
#include <kstat.h>
#endif

extern int _pthread_nlive(void); /* pthread.c: runnable fibers */

#define W_NONE  0
#define W_FD    1
#define W_PROBE 2

struct pw_slot {
    pthread_t owner;
    unsigned char kind;
    unsigned char mask;      /* fd bit for W_FD */
    unsigned char has_dl;
    unsigned char kick;
    uint32_t deadline;
    uint32_t next_probe;     /* W_PROBE */
};

static struct pw_slot pw_tbl[PTHREAD_MAX_THREADS];
static unsigned char pw_parked;
unsigned long pthread_wait_idle_sleeps;
unsigned long pthread_wait_rechecks;

int pthread_wait_deadline_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

uint32_t pthread_wait_now(void)
{
    struct maux_tickinfo ti;
    if (maux_tick(&ti) != 0)
        return 0;
    return (uint32_t)ti.ticks;
}

void pthread_wait_kick(void)
{
    unsigned char i;
    for (i = 0; i < PTHREAD_MAX_THREADS; i++)
        if (pw_tbl[i].kind)
            pw_tbl[i].kick = 1;
}

static struct pw_slot *pw_get(void)
{
    unsigned char i;
    pthread_t me = pthread_self();
    for (i = 0; i < PTHREAD_MAX_THREADS; i++)
        if (pw_tbl[i].kind == W_NONE) {
            pw_tbl[i].owner = me;
            return &pw_tbl[i];
        }
    return 0; /* unreachable: one wait per fiber, <= MAX fibers */
}

/* Earlier of two optional deadlines, wrap-safe. */
static void pw_near(uint32_t *best, unsigned char *have, uint32_t d)
{
    if (!*have || (int32_t)(d - *best) < 0) {
        *best = d;
        *have = 1;
    }
}

/* All live fibers are parked: one process sleep on the union of fd
 * masks until readiness or the nearest timeout/probe deadline. */
static void pw_idle_sleep(uint32_t now)
{
    unsigned char i, mask = 0, have = 0;
    uint32_t best = 0;
    for (i = 0; i < PTHREAD_MAX_THREADS; i++) {
        struct pw_slot *s = &pw_tbl[i];
        if (!s->kind)
            continue;
        if (s->kick)
            return;               /* someone must recheck now */
        if (s->kind == W_FD)
            mask |= s->mask;
        else
            pw_near(&best, &have, s->next_probe);
        if (s->has_dl)
            pw_near(&best, &have, s->deadline);
    }
    if (have && pthread_wait_deadline_reached(now, best))
        return;
    /* maux_poll deadline 0 means "forever"; nudge a real 0 to 1. */
    if (have && best == 0)
        best = 1;
    if (!mask && !have)
        return;                   /* nothing to wait on: avoid hang */
    pthread_wait_idle_sleeps++;
    (void)maux_poll(mask, have ? best : 0);
    /* Errors (EBADF fd closed, EINTR) fall through: each waiter
     * rechecks its own fd and reports individually. */
}

/* One step of the park loop. Returns 1 to stay parked. */
static int pw_park_step(struct pw_slot *s, uint32_t now)
{
    s->kick = 0;
    pw_parked++;
    if (pw_parked < (unsigned char)_pthread_nlive()) {
        pthread_yield();          /* serve runnable peers */
    } else {
        pw_idle_sleep(now);
        pthread_yield();          /* let other waiters recheck */
    }
    pw_parked--;
    return 1;
}

static int pw_wait(struct pw_slot *s, pthread_probe_fn probe, void *ctx,
                   unsigned interval)
{
    int r;
    for (;;) {
        uint32_t now = pthread_wait_now();
        pthread_wait_rechecks++;
        if (s->kind == W_FD) {
            r = maux_poll(s->mask, now ? now : 1);   /* non-blocking */
            if (r > 0)
                break;
            if (r < 0) {
                if (errno != EINTR) {
                    errno = EBADF;
                    break;
                }
            }
        } else if (pthread_wait_deadline_reached(now, s->next_probe)) {
            r = probe(ctx);
            if (r != 0)
                break;            /* done (>0) or device error (<0) */
            s->next_probe = now + interval;
        }
        if (s->has_dl && pthread_wait_deadline_reached(now, s->deadline)) {
            errno = ETIMEDOUT;
            r = 0;
            break;
        }
        pw_park_step(s, now);
    }
    s->kind = W_NONE;
    return r < 0 ? -1 : r;
}

int pthread_wait_fd_until(int fd, unsigned char events, uint32_t deadline,
                          unsigned char has_deadline)
{
    struct pw_slot *s;
    if (fd < 0 || fd > 7 || !(events & (PTHREAD_WAIT_IN | PTHREAD_WAIT_OUT))) {
        errno = EINVAL;
        return -1;
    }
    s = pw_get();
    s->mask = (unsigned char)(1u << fd);
    s->has_dl = has_deadline;
    s->deadline = deadline;
    s->kick = 0;
    s->kind = W_FD;
    return pw_wait(s, 0, 0, 0) > 0 ? events : (errno == ETIMEDOUT ? 0 : -1);
}

int pthread_wait_fd(int fd, unsigned char events, uint32_t timeout_ticks)
{
    return pthread_wait_fd_until(fd, events,
                                 pthread_wait_now() + timeout_ticks,
                                 timeout_ticks != PTHREAD_WAIT_FOREVER);
}

int pthread_wait_probe(pthread_probe_fn probe, void *ctx,
                       unsigned interval_ticks, uint32_t timeout_ticks)
{
    struct pw_slot *s;
    uint32_t now;
    if (!probe) {
        errno = EINVAL;
        return -1;
    }
    if (interval_ticks == 0)
        interval_ticks = 1;       /* bounded: never a busy spin */
    now = pthread_wait_now();
    s = pw_get();
    s->has_dl = timeout_ticks != PTHREAD_WAIT_FOREVER;
    s->deadline = now + timeout_ticks;
    s->next_probe = now;          /* probe immediately once */
    s->kick = 0;
    s->kind = W_PROBE;
    return pw_wait(s, probe, ctx, interval_ticks);
}

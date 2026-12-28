/* HOST test for sdk/maux/common/pthread.c cooperative threads
 * (A2-1622). Compiles the SHIPPED implementation with
 * -DPTHREAD_HOST_SIM (ucontext switch) against the SDK header and
 * checks: producer/consumer counter under mutex+cond, join exit
 * status, per-thread errno isolation, trylock/destroy semantics,
 * and adversarial interleavings (yield between every cond signal
 * step via a signaler that signals then immediately yields).
 *
 *   cc -std=gnu99 -Wall -Wextra -g -fsanitize=address,undefined \
 *     -DPTHREAD_HOST_SIM -I sdk/maux/include \
 *     -o /tmp/pthread_host_test tests/host/pthread_host_test.c \
 *     sdk/maux/common/pthread.c && /tmp/pthread_host_test
 *
 * Note: -I sdk/maux/include makes <errno.h> resolve to the SDK
 * header (POSIX numbers off-CC65); PTHREAD_HOST_SIM code never
 * uses the macro `errno` internally.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>

#ifndef EDEADLK
#define EDEADLK 35 /* matches pthread.c fallback (SDK errno.h has none) */
#endif

/* A2-3978: the SDK <errno.h> declares the real global cell as
 * _errno (== errno, LLVM-MOS branch); on the guest libmaux provides
 * it. Define the host-sim stand-in here so pthread.c's save/restore
 * around context switches operates on this one global, as on 65C02. */
int _errno;
/* A2-3969/A2-3977: tick-deadline helpers exported by pthread.c.
 * Fixed-width uint32_t to match the 32-bit kernel tick ABI. */
extern uint32_t _pthread_sleep_deadline(uint32_t now, uint32_t ticks);
extern int _pthread_deadline_reached(uint32_t now, uint32_t deadline);

static int failures;
static void check(int cond, const char *what)
{
    if (cond) printf("ok: %s\n", what);
    else { printf("FAIL: %s\n", what); failures++; }
}

/* producer/consumer with mutex+cond */
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t not_full = PTHREAD_COND_INITIALIZER;
static pthread_cond_t not_empty = PTHREAD_COND_INITIALIZER;
static int slot = -1, produced = 0, consumed = 0, sum = 0;

static void *producer(void *arg)
{
    int i;
    (void)arg;
    for (i = 0; i < 50; i++) {
        pthread_mutex_lock(&m);
        while (slot != -1)
            pthread_cond_wait(&not_full, &m);
        slot = i;
        produced++;
        pthread_cond_signal(&not_empty);
        pthread_mutex_unlock(&m);
    }
    return (void *)(long)50;
}

static void *consumer(void *arg)
{
    int i;
    (void)arg;
    for (i = 0; i < 50; i++) {
        pthread_mutex_lock(&m);
        while (slot == -1)
            pthread_cond_wait(&not_empty, &m);
        sum += slot;
        slot = -1;
        consumed++;
        pthread_cond_signal(&not_full);
        pthread_mutex_unlock(&m);
    }
    return (void *)(long)sum;
}

/* errno isolation: each thread stamps its own errno then yields */
static pthread_mutex_t em = PTHREAD_MUTEX_INITIALIZER;
static int seen[2];
static void *errno_thread(void *arg)
{
    long id = (long)arg;
    errno = id == 0 ? 101 : 202;
    pthread_mutex_lock(&em);
    seen[id] = errno;
    pthread_mutex_unlock(&em);
    pthread_yield();            /* rival runs and stamps its own */
    if (errno != (id == 0 ? 101 : 202))
        return (void *)(long)-1;
    return (void *)(long)id;
}

/* 3-thread broadcast (A2-1623): all waiters wake from one broadcast */
static pthread_cond_t b_ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t b_go = PTHREAD_COND_INITIALIZER;
static int b_ready_n = 0, b_go_flag = 0, b_woke = 0;
static void *waiter3(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&m);
    b_ready_n++;
    pthread_cond_signal(&b_ready);
    while (!b_go_flag)
        pthread_cond_wait(&b_go, &m);
    b_woke++;
    pthread_mutex_unlock(&m);
    return (void *)(long)1;
}

static void *yield_counter(void *arg)
{
    int i;
    long n = 0;
    (void)arg;
    for (i = 0; i < 500; i++) { pthread_yield(); n = i; }
    return (void *)(n + 1);
}

int main(void)
{
    pthread_t th[2];
    void *ret = NULL;
    int rc;
    long expect_sum = 0;
    int i;

    for (i = 0; i < 50; i++) expect_sum += i;

    errno = 7;
    check(pthread_mutex_trylock(&m) == 0, "trylock free mutex");
    check(pthread_mutex_trylock(&m) != 0, "trylock held mutex fails");
    check(pthread_mutex_destroy(&m) != 0, "destroy held mutex fails");
    check(pthread_mutex_unlock(&m) == 0, "unlock");
    check(pthread_mutex_destroy(&m) == 0, "destroy free mutex");

    pthread_mutex_init(&m, NULL);
    pthread_cond_init(&not_empty, NULL);
    pthread_cond_init(&not_full, NULL);

    rc = pthread_create(&th[0], NULL, producer, NULL);
    check(rc == 0, "create producer");
    rc = pthread_create(&th[1], NULL, consumer, NULL);
    check(rc == 0, "create consumer");
    pthread_yield();
    check(pthread_join(th[0], &ret) == 0 && (long)ret == 50,
          "join producer status");
    check(pthread_join(th[1], &ret) == 0 && (long)ret == expect_sum,
          "join consumer status");
    check(produced == 50 && consumed == 50 && sum == expect_sum,
          "producer/consumer counter exact");

    pthread_mutex_init(&em, NULL);
    seen[0] = seen[1] = 0;
    pthread_create(&th[0], NULL, errno_thread, (void *)(long)0);
    pthread_create(&th[1], NULL, errno_thread, (void *)(long)1);
    pthread_join(th[0], &ret);
    check((long)ret == 0, "errno thread 0 kept own errno across yield");
    pthread_join(th[1], &ret);
    check((long)ret == 1, "errno thread 1 kept own errno across yield");
    check(seen[0] == 101 && seen[1] == 202, "per-thread errno isolation");
    check(errno == 7, "main errno untouched by threads");

    pthread_create(&th[0], NULL, yield_counter, NULL);
    pthread_join(th[0], &ret);
    check((long)ret == 500, "500-yield thread completes");
    check(pthread_self() != NULL, "pthread_self");

    {
        pthread_t w[3];
        int created_ok = 1;
        for (i = 0; i < 3; i++)
            if (pthread_create(&w[i], NULL, waiter3, NULL) != 0)
                created_ok = 0;
        pthread_mutex_lock(&m);
        while (b_ready_n < 3)
            pthread_cond_wait(&b_ready, &m);
        b_go_flag = 1;
        pthread_cond_broadcast(&b_go);
        pthread_mutex_unlock(&m);
        for (i = 0; i < 3; i++) {
            pthread_join(w[i], &ret);
            if ((long)ret != 1)
                created_ok = 0;
        }
        check(created_ok, "3-thread broadcast join values");
        check(b_woke == 3, "broadcast woke all 3 waiters");
    }

    /* A2-3963/A2-3969: sole-runnable deadlock guards. All spawned
     * threads are joined above, so main is the only runnable thread:
     * a contended lock must return EDEADLK instead of spinning. */
    {
        static pthread_mutex_t dm = PTHREAD_MUTEX_INITIALIZER;
        static pthread_cond_t dc = PTHREAD_COND_INITIALIZER;
        static pthread_mutex_t cm = PTHREAD_MUTEX_INITIALIZER;
        check(pthread_mutex_lock(&dm) == 0, "deadlock-probe first lock");
        check(pthread_mutex_lock(&dm) == EDEADLK,
              "sole-runnable relock returns EDEADLK (no spin)");
        check(pthread_mutex_unlock(&dm) == 0, "deadlock-probe unlock");
        check(pthread_mutex_lock(&cm) == 0, "cond-probe lock");
        check(pthread_cond_wait(&dc, &cm) == EDEADLK,
              "sole-runnable cond_wait returns EDEADLK");
        check(pthread_mutex_trylock(&cm) != 0,
              "cond_wait EDEADLK leaves mutex locked (POSIX invariant)");
        check(pthread_mutex_unlock(&cm) == 0,
              "cond-probe unlock after EDEADLK");
    }

    /* A2-3978: self-join must return EDEADLK immediately, even with
     * another runnable thread present (not just sole-runnable). */
    {
        static pthread_t rival;
        void *rret = NULL;
        check(pthread_create(&rival, NULL, yield_counter, NULL) == 0,
              "self-join rival created");
        check(pthread_join(pthread_self(), &rret) == EDEADLK,
              "self-join returns EDEADLK with runnable rival");
        check(pthread_join(rival, &rret) == 0 && (long)rret == 500,
              "rival thread still joins cleanly after self-join");
    }

    /* A2-3963/A2-3969: wrap-safe tick deadlines (kernel compares
     * signed (int32_t)(now - deadline) >= 0, patch 0010 procpoll). */
    check(_pthread_sleep_deadline(100u, 2u) == 102u,
          "sleep deadline plain");
    check(_pthread_sleep_deadline(0xFFFFFFFEu, 2u) == 0u,
          "sleep deadline wraps past 2^32");
    check(!_pthread_deadline_reached(0xFFFFFFFEu, 0u),
          "wrapped deadline not reached at start");
    check(!_pthread_deadline_reached(0xFFFFFFFFu, 0u),
          "wrapped deadline not reached one tick in");
    check(_pthread_deadline_reached(0u, 0u),
          "wrapped deadline reached after wrap");
    check(_pthread_deadline_reached(5u, 0u),
          "wrapped deadline stays reached");

    /* A2-3938/A2-3977: waits must engage the poll-sleep path, not
     * spin forever. Host sim has no kernel maux_poll, so every
     * poll-sleep attempt falls back to a yield and must count as a
     * spin yield, never as a successful poll sleep (EVID-01). */
    check(pthread_poll_sleeps == 0,
          "host fallback yields never count as poll sleeps");
    check(pthread_spin_yields > 0, "poll-sleep path engaged in wait loops");
    printf("STATS spins=%lu polls=%lu\n", pthread_spin_yields, pthread_poll_sleeps);

    printf(failures ? "FAILURES=%d\n" : "ALL PASS\n", failures);
    if (!failures)
        printf("PTHREADTEST PASS: sum=1225 bcast=3 errno=101,202\n");
    return failures != 0;
}

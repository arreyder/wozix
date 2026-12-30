/* 65C02 guest smoke for <pthread.h> (A2-1622/A2-1623): producer/
 * consumer sum, 3-thread cond broadcast, per-thread errno.
 * Prints exactly one greppable banner and returns 0 on success:
 *   PTHREADTEST PASS: sum=1225 bcast=3 errno=101,202
 * Built by the pthreadtest.bin Makefile target; booted in the
 * 1-boot -nothrottle MAME smoke (scripts/test-a21623-mame.sh). */
#include <stdio.h>
#include <stdint.h>
#include <errno.h> /* real global errno (A2-3978) */
#include <pthread.h>

/* A2-3977 SDK-01: fixed-width deadline helpers from pthread.c,
 * exercised here at guest width (must be 32-bit on 65C02). */
extern uint32_t _pthread_sleep_deadline(uint32_t now, uint32_t ticks);
extern int _pthread_deadline_reached(uint32_t now, uint32_t deadline);

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t ready_c = PTHREAD_COND_INITIALIZER;
static pthread_cond_t go_c = PTHREAD_COND_INITIALIZER;
static int slot = -1, sum = 0, ready = 0, go = 0, woke = 0;
static int seen[2];

static void *producer(void *arg)
{
    int i;
    (void)arg;
    for (i = 0; i < 50; i++) {
        pthread_mutex_lock(&m);
        slot = i;
        pthread_cond_signal(&not_empty);
        pthread_mutex_unlock(&m);
        pthread_yield();
    }
    return (void *)(long)i;
}

static void *consumer(void *arg)
{
    int i;
    (void)arg;
    for (i = 0; i < 50; i++) {
        pthread_mutex_lock(&m);
        while (slot < 0)
            pthread_cond_wait(&not_empty, &m);
        sum += slot;
        slot = -1;
        pthread_mutex_unlock(&m);
    }
    return (void *)(long)sum;
}

static void *waiter(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&m);
    ready++;
    pthread_cond_signal(&ready_c);
    while (!go)
        pthread_cond_wait(&go_c, &m);
    woke++;
    pthread_mutex_unlock(&m);
    return (void *)(long)1;
}

static void *errno_thread(void *arg)
{
    long id = (long)arg;
    errno = id == 0 ? 101 : 202;
    pthread_yield();
    seen[id] = errno;
    return (void *)(long)(errno == (id == 0 ? 101 : 202) ? id : -1);
}

int main(void)
{
    pthread_t a, b, w[3], e[2];
    void *ra = NULL, *rb = NULL, *rw = NULL;
    int ok = 1, i;

    if (pthread_create(&a, NULL, producer, NULL) ||
        pthread_create(&b, NULL, consumer, NULL))
        ok = 0;
    pthread_join(a, &ra);
    pthread_join(b, &rb);
    if ((long)rb != 1225 || (long)ra != 50 || sum != 1225)
        ok = 0;

    for (i = 0; i < 3; i++)
        if (pthread_create(&w[i], NULL, waiter, NULL))
            ok = 0;
    pthread_mutex_lock(&m);
    while (ready < 3)
        pthread_cond_wait(&ready_c, &m);
    go = 1;
    pthread_cond_broadcast(&go_c);
    pthread_mutex_unlock(&m);
    for (i = 0; i < 3; i++) {
        pthread_join(w[i], &rw);
        if ((long)rw != 1)
            ok = 0;
    }
    if (woke != 3)
        ok = 0;

    for (i = 0; i < 2; i++)
        if (pthread_create(&e[i], NULL, errno_thread, (void *)(long)i))
            ok = 0;
    for (i = 0; i < 2; i++) {
        pthread_join(e[i], &rw);
        if ((long)rw != i)
            ok = 0;
    }
    if (seen[0] != 101 || seen[1] != 202)
        ok = 0;

    /* A2-3977: guest-width (32-bit) deadline arithmetic. The
     * 0x0001FFFF vs 0x00020000 case is exactly what the old 16-bit
     * helpers got wrong (truncated now=0xFFFF, deadline=0 read as
     * already reached). */
    if (_pthread_sleep_deadline(0x00020000u, 2u) != 0x00020002u)
        ok = 0;
    if (_pthread_deadline_reached(0x0001FFFFu, 0x00020000u))
        ok = 0;
    if (!_pthread_deadline_reached(0x00020000u, 0x00020000u))
        ok = 0;
    if (!_pthread_deadline_reached(0x00020005u, 0x00020000u))
        ok = 0;
    if (_pthread_deadline_reached(0xFFFFFFFFu, 0u))
        ok = 0;
    if (!_pthread_deadline_reached(0u, 0u))
        ok = 0;

    if (!ok) {
        puts("PTHREADTEST FAIL");
        return 1;
    }
    printf("PTHREADTEST PASS: sum=%d bcast=%d errno=%d,%d\n",
           sum, woke, seen[0], seen[1]);
    return 0;
}

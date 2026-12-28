/* A2-3938: real multi-tasking consumer for cooperative <pthread.h>.
 *
 * Bounded-queue (4 slots) producer/consumer over mutex+cond:
 * the producer fiber streams 120 values, the consumer fiber (main)
 * sums them. Waits spin-yield 7 times then maux_poll-sleep the
 * process, so a starved side costs kernel-scheduled ticks instead of
 * 100% 65C02 spin — counters printed for the bench:
 *   PTCONSUMER PASS: n=120 sum=S spins=Y polls=P
 *
 * -DPT_STATE_MACHINE builds the thread-free state-machine equivalent
 * (same queue, producer inlined in the consumer loop, no pthread
 * symbols): identical n/sum line (spins/polls omitted), so the two
 * binaries diff on checksum and compare on size/cycles.
 *
 * Host sim: cc -DPTHREAD_HOST_SIM -I sdk/maux/include \
 *   tests/guest/pthread_consumer.c sdk/maux/common/pthread.c
 */
#include <stdio.h>
#ifndef PT_STATE_MACHINE
#include <pthread.h>
#endif

#define NITEMS 120
#define QSLOTS 4

static unsigned char queue[QSLOTS];
static int qhead, qtail, qcount;
static unsigned sum;
static int consumed;

static unsigned char item_value(int i)
{
    return (unsigned char)((i * 7 + 3) & 0xFF);
}

#ifndef PT_STATE_MACHINE
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t not_full = PTHREAD_COND_INITIALIZER;

static void *producer(void *arg)
{
    int i;
    (void)arg;
    for (i = 0; i < NITEMS; i++) {
        pthread_mutex_lock(&m);
        while (qcount == QSLOTS)
            pthread_cond_wait(&not_full, &m);
        queue[qtail] = item_value(i);
        qtail = (qtail + 1) % QSLOTS;
        qcount++;
        pthread_cond_signal(&not_empty);
        pthread_mutex_unlock(&m);
        /* slow-stream pacing: every 16th item the producer naps
         * (poll sleep), so the consumer's cond_wait must engage
         * its own poll sleep instead of spinning 100%. */
        if ((i % 16) == 15)
            pthread_sleep_ticks(3);
    }
    return NULL;
}

int main(void)
{
    pthread_t th;
    if (pthread_create(&th, NULL, producer, NULL) != 0) {
        puts("PTCONSUMER FAIL: create");
        return 1;
    }
    while (consumed < NITEMS) {
        pthread_mutex_lock(&m);
        while (qcount == 0)
            pthread_cond_wait(&not_empty, &m);
        sum += queue[qhead];
        qhead = (qhead + 1) % QSLOTS;
        qcount--;
        consumed++;
        pthread_cond_signal(&not_full);
        pthread_mutex_unlock(&m);
    }
    if (pthread_join(th, NULL) != 0) {
        puts("PTCONSUMER FAIL: join");
        return 1;
    }
    printf("PTCONSUMER PASS: n=%d sum=%u spins=%lu polls=%lu\n",
           consumed, sum, pthread_spin_yields, pthread_poll_sleeps);
    return 0;
}
#else
int main(void)
{
    int i;
    for (i = 0; i < NITEMS; i++) {
        /* produce one, then consume one: no fibers, same queue */
        queue[qtail] = item_value(i);
        qtail = (qtail + 1) % QSLOTS;
        qcount++;
        sum += queue[qhead];
        qhead = (qhead + 1) % QSLOTS;
        qcount--;
        consumed++;
    }
    printf("PTCONSUMER PASS: n=%d sum=%u\n", consumed, sum);
    return 0;
}
#endif

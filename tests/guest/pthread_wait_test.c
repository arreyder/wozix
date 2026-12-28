/* A2-4082 (GH #75): guest link/size fixture for <pthread_wait.h>.
 * Same program as a plain pthread consumer plus one fd wait and one
 * probe wait, so the map delta vs pthreadtest measures the opt-in
 * wait layer. Built by `make .../pthreadwaittest.bin` (no MAME). */
#include <pthread.h>
#include <pthread_wait.h>

static volatile int done;
static int probe(void *c) { (void)c; return done ? 1 : 0; }
static void *worker(void *a) { (void)a; pthread_yield(); done = 1; return 0; }

int main(void)
{
    pthread_t t;
    int r;
    pthread_create(&t, 0, worker, 0);
    r = pthread_wait_probe(probe, 0, 1, 600);
    pthread_join(t, 0);
    if (r != 1)
        return 1;
    return pthread_wait_fd(0, PTHREAD_WAIT_IN, 0) < 0 ? 2 : 0;
}

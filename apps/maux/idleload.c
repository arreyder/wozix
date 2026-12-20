/* A2-2217: bounded idle-session load and responsiveness probe (HOST/sim).
 *
 * This is a measurement tool, not part of the workstation image:
 *  - sessions N : fork N orphaned PTY relay pollers that mimic an idle
 *                 inetd session (one live PTY pair each, poll the master
 *                 with a 6-tick deadline, repeat).  The parent returns the
 *                 shell immediately; the children stay until the sim ends.
 *  - probe N [SEED] [HOGS] : N pipe-wake samples in 60 Hz ticks.  A child
 *                 sleeps a pseudo-random 1..20 ticks, stamps maux_tick()
 *                 and writes it down a pipe; the parent blocks in
 *                 maux_poll() on the read end and records now-stamp when it
 *                 wakes.  Optional CPU hogs exercise foreground fairness.
 *  - net N : N TCP round trips to the sim W5100 echo peer (203.0.113.1:7),
 *                 stamped in ticks around write+read.
 *  - burn T : count a volatile loop for T ticks (foreground work rate).
 *
 * Output lines are prefixed IDLELOAD/WAKE/NETWAKE/BURN so the host gate can
 * parse raw samples and compute p50/p95/p99.  Ticks are 1/60 s; the probe is
 * deliberately short so the whole matrix fits the bounded evidence run.
 */
#include <errno.h>
#include <kstat.h>
#include <ksock.h>
#include <maux.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned long now_ticks(void)
{
    struct maux_tickinfo ti;
    return maux_tick(&ti) == 0 ? ti.ticks : 0;
}

static void sort_ticks(unsigned long *v, int n)
{
    int i, j;
    for (i = 1; i < n; i++) {
        unsigned long x = v[i];
        j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
}

static unsigned long rank_tick(const unsigned long *v, int n, int pct)
{
    int rank;
    if (n <= 0)
        return 0;
    rank = (n * pct + 99) / 100;       /* nearest-rank ceiling */
    if (rank < 1)
        rank = 1;
    if (rank > n)
        rank = n;
    return v[rank - 1];
}

static void print_stat(const char *tag, unsigned long *v, int n)
{
    sort_ticks(v, n);
    printf("%s n=%d p50=%lu p95=%lu p99=%lu max=%lu ticks\n", tag, n,
           rank_tick(v, n, 50), rank_tick(v, n, 95), rank_tick(v, n, 99),
           n > 0 ? v[n - 1] : 0UL);
}

static int sessions(int n)
{
    int i;
    if (n < 1 || n > 3) {
        printf("IDLELOAD sessions bad-n=%d\n", n);
        return 1;
    }
    for (i = 0; i < n; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            static const unsigned char ip[4] = { 203, 0, 113, 1 };
            int m = -1, s = -1, idx = -1, sk = -1;
            if (pty_open_any(&m, &s, &idx) < 0)
                _exit(1);
            sk = ksock_open(KSOCK_UDP, ip, 9, 0);
            for (;;) {
                unsigned long t;
                if (sk >= 0)
                    (void)ksock_status(sk);   /* inetd serve() net_poll cost */
                t = now_ticks();
                (void)maux_poll(MAUX_POLL_FD(m), t + 6UL);
            }
        }
        if (pid < 0) {
            printf("IDLELOAD sessions fork-fail=%d\n", i);
            return 1;
        }
    }
    printf("IDLELOAD sessions=%d ready\n", n);
    return 0;
}

static int probe(int n, unsigned seed, int hogs)
{
    int pfd[2];
    pid_t child, hog[8];
    int hi = 0, i, got = 0;
    unsigned long deadline;
    static unsigned long lat[400];

    if (n < 1 || n > 400)
        n = 64;
    if (hogs < 0)
        hogs = 0;
    if (hogs > 8)
        hogs = 8;
    for (hi = 0; hi < hogs; hi++) {
        hog[hi] = fork();
        if (hog[hi] == 0) {
            volatile unsigned long v = 0;
            for (;;)
                v++;
        }
        if (hog[hi] < 0)
            break;
    }
    if (pipe(pfd) < 0) {
        printf("IDLELOAD probe pipe-fail\n");
        return 1;
    }
    child = fork();
    if (child == 0) {
        close(pfd[0]);
        for (i = 0; i < n; i++) {
            unsigned long sent;
            unsigned delay = 1UL + (unsigned long)((i * 37 + (int)seed) % 20);
            maux_poll(0, now_ticks() + delay);
            sent = now_ticks();
            if (write(pfd[1], &sent, sizeof sent) != (ssize_t)sizeof sent)
                _exit(2);
        }
        close(pfd[1]);
        _exit(0);
    }
    close(pfd[1]);
    if (child < 0) {
        printf("IDLELOAD probe fork-fail\n");
        return 1;
    }
    deadline = now_ticks() + (unsigned long)n * 30UL + 120UL;
    while (got < n && now_ticks() < deadline) {
        unsigned long sent = 0, now;
        int r = maux_poll(MAUX_POLL_FD(pfd[0]), now_ticks() + 120UL);
        if (r <= 0)
            continue;
        if (read(pfd[0], &sent, sizeof sent) != (ssize_t)sizeof sent)
            break;
        now = now_ticks();
        lat[got++] = now >= sent ? now - sent : 0UL;
    }
    close(pfd[0]);
    if (got < n) {
        printf("IDLELOAD probe timeout got=%d want=%d\n", got, n);
        kill(child, SIGKILL);
    }
    waitpid(child, 0, 0);
    for (i = 0; i < hi; i++)
        kill(hog[i], SIGKILL);
    for (i = 0; i < hi; i++)
        waitpid(hog[i], 0, 0);
    print_stat("WAKE", lat, got);
    printf("IDLELOAD probe n=%d seed=%u hogs=%d ready\n", n, seed, hogs);
    return got == n ? 0 : 1;
}

static int netprobe(int n)
{
    static const unsigned char ip[4] = { 203, 0, 113, 1 };
    int fd, i;
    unsigned char c = 'x';
    static unsigned long lat[200];

    if (n < 1 || n > 200)
        n = 32;
    fd = ksock_open(KSOCK_TCP, ip, 7, 0);
    if (fd < 0) {
        printf("IDLELOAD net open-fail errno=%d\n", errno);
        return 1;
    }
    for (i = 0; i < n; i++) {
        unsigned long t0 = now_ticks(), t1;
        unsigned char r = 0;
        if (write(fd, &c, 1) != 1)
            break;
        if (read(fd, &r, 1) != 1)
            break;
        t1 = now_ticks();
        lat[i] = t1 >= t0 ? t1 - t0 : 0UL;
    }
    close(fd);
    print_stat("NETWAKE", lat, i);
    printf("IDLELOAD net n=%d done=%d ready\n", n, i);
    return i == n ? 0 : 1;
}

static int burn(int ticks)
{
    unsigned long t0, t1, loops = 0;
    volatile unsigned long x = 0;
    if (ticks < 1)
        ticks = 60;
    t0 = now_ticks();
    do {
        x++;
        loops++;
        t1 = now_ticks();
    } while (t1 - t0 < (unsigned long)ticks);
    printf("BURN ticks=%lu loops=%lu x=%lu\n", t1 - t0, loops, (unsigned long)x);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "sessions"))
        return sessions(atoi(argv[2]));
    if (argc >= 3 && !strcmp(argv[1], "probe")) {
        unsigned seed = argc >= 4 ? (unsigned)atoi(argv[3]) : 7u;
        int hogs = argc >= 5 ? atoi(argv[4]) : 0;
        return probe(atoi(argv[2]), seed, hogs);
    }
    if (argc >= 3 && !strcmp(argv[1], "net"))
        return netprobe(atoi(argv[2]));
    if (argc >= 3 && !strcmp(argv[1], "burn"))
        return burn(atoi(argv[2]));
    printf("usage: idleload sessions N | probe N [SEED] [HOGS] | net N | burn T\n");
    return 2;
}

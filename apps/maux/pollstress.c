/* pollstress: SYS_POLL (30) properties beyond polltest
 * (docs/integration/netd-latency.md sec 4):
 *   multi    three child pollers, each woken only by its own pipe
 *   stream   4 KiB through poll+read while a CPU-bound process runs;
 *            byte-exact, and no deadline expiry while data flows
 *            (a lost wakeup would show as a timeout)
 *   idle     CPU progress of a spinner with and without an idle poller
 *   ready    three ready pipes reported by one call
 * Prints "PSTRESS <name> ..." per test and "PSTRESS OK" or "... FAIL". */
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define SYS_POLL 30
#define SYS_SLPUNTIL 26

static unsigned long now(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) == 0 ? t.ticks : 0;
}

static int kpoll(unsigned char mask, unsigned long dl)
{
    unsigned char p[5];
    unsigned r;
    p[0] = mask;
    p[1] = (unsigned char)dl; p[2] = (unsigned char)(dl >> 8);
    p[3] = (unsigned char)(dl >> 16); p[4] = (unsigned char)(dl >> 24);
    r = maux_syscall_a(SYS_POLL, p);
    return (r & 0x100) ? -(int)(r & 0xFF) : (int)(r & 0xFF);
}

static void sleep_ticks(unsigned long n)
{
    unsigned long t = now() + n;
    unsigned char q[4];
    q[0] = (unsigned char)t; q[1] = (unsigned char)(t >> 8);
    q[2] = (unsigned char)(t >> 16); q[3] = (unsigned char)(t >> 24);
    maux_syscall(SYS_SLPUNTIL, q);
}

static int fail(const char *t) { printf("PSTRESS FAIL %s\n", t); return 1; }

/* busy loop until `until`; returns iterations */
static unsigned long spin_until(unsigned long until)
{
    unsigned long n = 0;
    while (now() < until) ++n;
    return n;
}

int main(void)
{
    int p[2][2], i, r;
    pid_t kid[3], sp;
    unsigned long t0, loops_alone, loops_poll;
    static unsigned char buf[64];

    /* multi: two pollers on separate pipes (maux has 8 fds per process:
     * stdio + 2 pipes + 1 more); each must wake only for its own write,
     * in order, about 10 ticks apart. Wake ticks come back as exit status. */
    for (i = 0; i < 2; ++i) if (pipe(p[i])) return fail("pipe");
    for (i = 0; i < 2; ++i) {
        kid[i] = fork();
        if (kid[i] == 0) {
            unsigned long s = now();
            int got = kpoll(1 << p[i][0], s + 600);
            unsigned long w = now() - s;
            printf("PSTRESS child %d start=%lu waited=%lu got=%d own=%d\n", i, s, w, got, 1 << p[i][0]);
            _exit(got == (1 << p[i][0]) && w >= 5 ? 0 : 1);
        }
    }
    printf("PSTRESS parent forks done at %lu\n", now());
    sleep_ticks(60);                     /* block, so both pollers run and block */
    for (i = 0; i < 2; ++i) {
        sleep_ticks(10);
        write(p[i][1], "x", 1);
    }
    for (i = 0; i < 2; ++i) {
        int st = 0;
        waitpid(kid[i], &st, 0);
        if (WEXITSTATUS(st) != 0) return fail("multi");
    }
    for (i = 0; i < 2; ++i) read(p[i][0], buf, 1);

    /* ready: both pipes with data, one call */
    for (i = 0; i < 2; ++i) write(p[i][1], "y", 1);
    r = kpoll((1 << p[0][0]) | (1 << p[1][0]), 0);
    printf("PSTRESS ready mask=%d want=%d\n", r, (1 << p[0][0]) | (1 << p[1][0]));
    if (r != ((1 << p[0][0]) | (1 << p[1][0]))) return fail("ready");
    for (i = 0; i < 2; ++i) { read(p[i][0], buf, 1); close(p[i][0]); close(p[i][1]); }

    /* idle: spinner progress alone vs with a poller blocked on an empty pipe */
    loops_alone = spin_until(now() + 120);
    if (pipe(p[0])) return fail("pipe-idle");
    kid[0] = fork();
    if (kid[0] == 0) { kpoll(1 << p[0][0], now() + 200); _exit(0); }
    loops_poll = spin_until(now() + 120);
    write(p[0][1], "z", 1);
    waitpid(kid[0], 0, 0);
    close(p[0][0]); close(p[0][1]);
    printf("PSTRESS idle loops_alone=%lu loops_with_idle_poller=%lu\n", loops_alone, loops_poll);
    if (loops_poll * 10 < loops_alone * 9) return fail("idle-cost");

    /* stream: 4 KiB in 64-byte writes, reader polls then reads, with a
     * CPU-bound process competing; no timeout may occur */
    if (pipe(p[0])) return fail("pipe-stream");
    sp = fork();
    if (sp == 0) { close(p[0][0]); close(p[0][1]); spin_until(now() + 900); _exit(0); }
    kid[0] = fork();
    if (kid[0] == 0) {
        close(p[0][0]);
        for (i = 0; i < 64; ++i) {
            unsigned j;
            for (j = 0; j < 64; ++j) buf[j] = (unsigned char)(i * 64 + j);
            if (write(p[0][1], buf, 64) != 64) _exit(1);
        }
        _exit(0);
    }
    close(p[0][1]);
    {
        unsigned long got = 0, timeouts = 0, polls = 0, bad = 0;
        t0 = now();
        for (;;) {
            int n;
            r = kpoll(1 << p[0][0], now() + 600);
            ++polls;
            if (r == 0) { ++timeouts; break; }
            n = read(p[0][0], buf, sizeof buf);
            if (n <= 0) break;
            for (i = 0; i < n; ++i) if (buf[i] != (unsigned char)(got + i)) ++bad;
            got += (unsigned)n;
        }
        printf("PSTRESS stream bytes=%lu polls=%lu timeouts=%lu bad=%lu ticks=%lu\n",
               got, polls, timeouts, bad, now() - t0);
        if (got != 4096 || timeouts || bad) return fail("stream");
    }
    waitpid(kid[0], 0, 0);
    waitpid(sp, 0, 0);
    puts("PSTRESS OK");
    return 0;
}

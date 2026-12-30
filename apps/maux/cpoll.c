/* maux_poll() SDK regression suite (cc65 + LLVM-MOS) for SYS_POLL (call 30).
 *
 * Tests:
 *  1. Already-ready pipe read end (deadline == 0 returns immediately)
 *  2. Non-blocking poll on empty pipe (deadline == current ticks -> 0)
 *  3. Deadline timeout on empty pipe (returns 0 after >= N ticks)
 *  4. Zero-mask deadline wait (maux_poll(0, t0 + 15) -> 0 after >= 15 ticks)
 *  5. Delayed wake from child writer before deadline
 *  6. Multiple descriptors: selective readiness & simultaneous multi-bit ready
 *  7. Always-ready non-pipe fds (/dev/null, pipe write end)
 *  8. EOF readiness: both already-closed writer and writer closing while blocked
 *  9. Invalid descriptors: closed fd, console tty (fd 0), mixed valid+closed
 *     -> -1, errno == EINVAL, maux_oserror() == MAUX_ERR_INVAL (no partial mask)
 * 10. Held signal (SIGINT) interrupts blocking maux_poll -> -1, EINTR, handler ran
 * 11. Concurrent multi-process polling: two children + parent exchanging
 *     byte-exact replies across multiple pipes via maux_poll
 * 12. Graceful ENOSYS check when run on a kernel without patch 0010. */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned char bad, checks;
static volatile sig_atomic_t got_sig;

#define CHECK(cond, what)                                                \
    do {                                                                 \
        ++checks;                                                        \
        if (!(cond)) {                                                   \
            printf("FAIL %s (errno=%d os=%02X)\n", what, errno,          \
                   (unsigned)maux_oserror());                            \
            bad = 1;                                                     \
        }                                                                \
    } while (0)

static unsigned long now_ticks(void)
{
    struct maux_tickinfo ti;
    return maux_tick(&ti) == 0 ? ti.ticks : 0;
}

static void on_int(int sig)
{
    got_sig = (sig_atomic_t)sig;
}

static void sleep_ticks(unsigned n)
{
    unsigned long dl = now_ticks() + (unsigned long)n;
    /* maux_poll(0, dl) sleeps until deadline using SLP_CHAN */
    maux_poll(0, dl);
}

int main(void)
{
    int a[2], b[2], nfd, r;
    unsigned long t0, t1;
    unsigned char ch, want;
    pid_t p1, p2;
    int st = 0;
    unsigned i;

#ifdef __CC65__
    const char *tc = "cc65";
#else
    const char *tc = "llvm";
#endif

    if (pipe(a) < 0) {
        printf("CPOLL %s FAIL pipe\n", tc);
        return 1;
    }

    /* Probe SYS_POLL availability: on stock maux 1.0 without patch 0010,
     * maux_poll must fail cleanly with -1, errno == ENOSYS, MAUX_ERR_NOSYS. */
    errno = 0;
    r = maux_poll(MAUX_POLL_FD(a[1]), 0);
    if (r < 0 && maux_oserror() == MAUX_ERR_NOSYS) {
        CHECK(errno == ENOSYS, "ENOSYS without patch 0010");
        close(a[0]);
        close(a[1]);
        printf("CPOLL %s NOSYS %u checks (%s)\n", tc, checks, bad ? "FAIL" : "OK");
        return bad;
    }

    /* 1. Pipe write end is always ready in v1 */
    CHECK(r == MAUX_POLL_FD(a[1]), "pipe write end always ready");

    /* 2. Non-blocking poll on empty pipe using current tick count */
    t0 = now_ticks();
    r = maux_poll(MAUX_POLL_FD(a[0]), t0 ? t0 : 1UL);
    CHECK(r == 0, "non-blocking empty pipe -> 0");

    /* 3. Deadline timeout on empty pipe (writer still open) */
    t0 = now_ticks();
    r = maux_poll(MAUX_POLL_FD(a[0]), t0 + 20UL);
    t1 = now_ticks();
    CHECK(r == 0 && (t1 - t0) >= 20UL, "deadline timeout >=20 ticks");

    /* 4. Zero-mask deadline wait */
    t0 = now_ticks();
    r = maux_poll(0, t0 + 12UL);
    t1 = now_ticks();
    CHECK(r == 0 && (t1 - t0) >= 12UL, "zero-mask deadline wait");

    /* 5. Already-ready pipe read end */
    ch = 'A';
    CHECK(write(a[1], &ch, 1) == 1, "write ready byte");
    r = maux_poll(MAUX_POLL_FD(a[0]), 0);
    CHECK(r == MAUX_POLL_FD(a[0]), "already-ready pipe");
    ch = 0;
    CHECK(read(a[0], &ch, 1) == 1 && ch == 'A', "read ready byte");

    /* 6. Delayed wake from child writer before deadline */
    p1 = fork();
    if (p1 == 0) {
        ch = 'W';
        sleep_ticks(15);
        write(a[1], &ch, 1);
        _exit(0);
    }
    t0 = now_ticks();
    r = maux_poll(MAUX_POLL_FD(a[0]), t0 + 240UL);
    t1 = now_ticks();
    CHECK(r == MAUX_POLL_FD(a[0]) && (t1 - t0) < 200UL, "delayed child wake");
    ch = 0;
    CHECK(read(a[0], &ch, 1) == 1 && ch == 'W', "read woken byte");
    waitpid(p1, &st, 0);

    /* 7. Multiple descriptors: selective ready & simultaneous multi-bit ready */
    CHECK(pipe(b) == 0, "pipe b");
    ch = 'B';
    write(b[1], &ch, 1);
    r = maux_poll((unsigned char)(MAUX_POLL_FD(a[0]) | MAUX_POLL_FD(b[0])), 0);
    CHECK(r == MAUX_POLL_FD(b[0]), "multi-fd selective ready b");
    ch = 'C';
    write(a[1], &ch, 1);
    r = maux_poll((unsigned char)(MAUX_POLL_FD(a[0]) | MAUX_POLL_FD(b[0])), 0);
    CHECK(r == (MAUX_POLL_FD(a[0]) | MAUX_POLL_FD(b[0])), "multi-fd both ready");
    read(a[0], &ch, 1);
    read(b[0], &ch, 1);

    /* 8. /dev/null is always ready */
    nfd = open("/dev/null", O_RDONLY);
    CHECK(nfd >= 0, "open /dev/null");
    if (nfd >= 0) {
        r = maux_poll(MAUX_POLL_FD(nfd), 0);
        CHECK(r == MAUX_POLL_FD(nfd), "/dev/null always ready");
        close(nfd);
    }

    /* 9. EOF readiness: immediate when writer closed, and async while blocked */
    close(b[1]);
    r = maux_poll(MAUX_POLL_FD(b[0]), now_ticks() + 60UL);
    CHECK(r == MAUX_POLL_FD(b[0]) && read(b[0], &ch, 1) == 0, "immediate EOF ready");
    close(b[0]);

    CHECK(pipe(b) == 0, "pipe b2 for async EOF");
    p1 = fork();
    if (p1 == 0) {
        close(b[0]);
        sleep_ticks(12);
        close(b[1]);
        _exit(0);
    }
    close(b[1]);
    t0 = now_ticks();
    r = maux_poll(MAUX_POLL_FD(b[0]), t0 + 240UL);
    t1 = now_ticks();
    CHECK(r == MAUX_POLL_FD(b[0]) && (t1 - t0) < 200UL && read(b[0], &ch, 1) == 0,
          "async EOF wakes blocked poller");
    close(b[0]);
    waitpid(p1, &st, 0);

    /* 10. Invalid descriptors: closed fd, console tty (fd 0), mixed valid+closed */
    errno = 0;
    r = maux_poll(MAUX_POLL_FD(b[0]), 0);
    CHECK(r == -1 && errno == EINVAL && maux_oserror() == MAUX_ERR_INVAL, "closed fd EINVAL");

    errno = 0;
    r = maux_poll(MAUX_POLL_FD(0), 0);
    CHECK(r == -1 && errno == EINVAL && maux_oserror() == MAUX_ERR_INVAL, "console tty EINVAL");

    /* Mixed ready fd (a[1]) + closed fd (b[0]): must fail atomically, no partial mask */
    errno = 0;
    r = maux_poll((unsigned char)(MAUX_POLL_FD(a[1]) | MAUX_POLL_FD(b[0])), 0);
    CHECK(r == -1 && errno == EINVAL && maux_oserror() == MAUX_ERR_INVAL, "mixed valid+closed EINVAL");

    /* 11. Held signal interrupts blocking maux_poll -> -1/EINTR + handler dispatch */
    got_sig = 0;
    CHECK(signal(SIGINT, on_int) != SIG_ERR, "install SIGINT handler");
    {
        pid_t parent = getpid();
        p1 = fork();
        if (p1 == 0) {
            sleep_ticks(12);
            kill(parent, SIGINT);
            _exit(0);
        }
        errno = 0;
        r = maux_poll(MAUX_POLL_FD(a[0]), 0);
        CHECK(r == -1 && errno == EINTR && maux_oserror() == MAUX_ERR_INTR && got_sig == SIGINT,
              "SIGINT interrupts maux_poll");
        waitpid(p1, &st, 0);
    }
    signal(SIGINT, SIG_DFL);

    /* 12. Concurrent multi-process polling: parent and worker 1 exchange
     * 32 byte-exact messages via maux_poll while worker 2 concurrently polls
     * zero-mask deadlines on the shared SLP_CHAN / K_SLP_DL wait queue. */
    close(a[0]);
    close(a[1]);
    CHECK(pipe(a) == 0 && pipe(b) == 0, "concurrent pipes");
    p1 = fork();
    if (p1 == 0) {
        /* Worker 1: echo +1 on pipe a[0] -> b[1] using maux_poll */
        close(a[1]);
        close(b[0]);
        for (;;) {
            int pr = maux_poll(MAUX_POLL_FD(a[0]), now_ticks() + 300UL);
            if (pr != MAUX_POLL_FD(a[0]))
                break;
            if (read(a[0], &ch, 1) != 1)
                break;
            ch = (unsigned char)(ch + 1);
            if (write(b[1], &ch, 1) != 1)
                _exit(2);
        }
        close(a[0]);
        close(b[1]);
        _exit(0);
    }
    p2 = fork();
    if (p2 == 0) {
        /* Worker 2: concurrent poller using zero-mask deadlines on SLP_CHAN
         * to stress shared SLP_CHAN / K_SLP_DL wakeup fairness! */
        close(a[0]); close(a[1]);
        close(b[0]); close(b[1]);
        for (i = 0; i < 6; ++i)
            maux_poll(0, now_ticks() + 4UL);
        _exit(0);
    }
    close(a[0]);
    close(b[1]);
    {
        int ok_pp = 1;
        for (i = 0; i < 32; ++i) {
            unsigned char out = (unsigned char)(0x20 + i);
            want = (unsigned char)(out + 1);
            if (write(a[1], &out, 1) != 1) { ok_pp = 0; break; }
            r = maux_poll(MAUX_POLL_FD(b[0]), now_ticks() + 300UL);
            if (r != MAUX_POLL_FD(b[0])) { ok_pp = 0; break; }
            if (read(b[0], &ch, 1) != 1 || ch != want) { ok_pp = 0; break; }
        }
        close(a[1]);
        close(b[0]);
        waitpid(p1, &st, 0);
        CHECK(ok_pp && WIFEXITED(st) && WEXITSTATUS(st) == 0, "concurrent poll pingpong 32x");
        waitpid(p2, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "concurrent SLP_CHAN poller");
    }

    printf("CPOLL %s %s %u checks\n", tc, bad ? "FAIL" : "OK", checks);
    return bad;
}

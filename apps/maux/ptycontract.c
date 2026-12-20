/* A2-2217: deterministic PTY / SYS_POLL / poll() contract matrix.
 *
 * Runs on the direct-boot workstation card (console fd 0 is a PTY slave).
 * Every check is guest-side and self-timing, so SKIP cannot stand in for
 * PASS: the host gate fails unless the final PTYCONTRACT line reports
 * passed == total > 0 and no FAIL line appeared.
 *
 * Coverage:
 *  - empty master with live slave: no false readiness, real sleep/EAGAIN
 *  - pending data and drained data -> EAGAIN (master and slave directions)
 *  - canonical line commit, erase/clamp, ^D mid-line and empty-line EOF
 *  - raw slave mode and raw->canonical stale CMT clamp (A2-1687)
 *  - final close EOF/HUP with and without queued bytes (PTY and pipes)
 *  - poll() timeout 0, finite, indefinite (-1); raw maux_poll mask=0 sleeps
 *  - SIGINT interrupts poll() and raw maux_poll() with EINTR + handler
 *  - mixed ready sources (raw mask and pollfd array), selective wake
 *  - console key arrival through the real console PTY
 *  - actual sleep/wake via fork delay, syscall-delta busy-loop bounds
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static unsigned total, failed;
static volatile sig_atomic_t got_sig;

static void check(int ok, const char *what)
{
    ++total;
    if (!ok) {
        ++failed;
        printf("FAIL %s errno=%d os=%02X\n", what, errno,
               (unsigned)maux_oserror());
    }
}

static void budget(const char *what, int ok, unsigned long ds, unsigned long dt)
{
    ++total;
    if (!ok) {
        ++failed;
        printf("FAIL %s ds=%lu dt=%lu\n", what, ds, dt);
    }
}

static unsigned long now_ticks(void)
{
    struct maux_tickinfo ti;
    return maux_tick(&ti) == 0 ? ti.ticks : 0;
}

static unsigned long sys_calls(void)
{
    struct maux_kstat_sys k;
    if (maux_kstat_sys(&k) < 0)
        return 0;
    return k.syscalls;
}

static int poll1(int fd, short events, int timeout, short *got)
{
    struct pollfd p;
    int r;
    p.fd = fd;
    p.events = events;
    p.revents = 0;
    r = poll(&p, 1, timeout);
    *got = p.revents;
    return r;
}

static int nb(int fd, int on)
{
    if (fcntl(fd, F_SETFL, on ? O_NONBLOCK : 0) < 0)
        return 0;
    return ((fcntl(fd, F_GETFL) & O_NONBLOCK) != 0) == (on != 0);
}

static int open_pair(int *m, int *s)
{
    if (pty_open_pair(1, m, s) < 0)
        return 0;
    if (*m < 0 || *m >= 8 || *s < 0 || *s >= 8) {
        close(*m);
        close(*s);
        return 0;
    }
    return 1;
}

static int set_mode(int fd, int canon, int echo, int opost)
{
    struct termios t;
    memset(&t, 0, sizeof t);
    t.c_lflag = (canon ? ICANON : 0) | (echo ? ECHO : 0);
    t.c_oflag = opost ? OPOST : 0;
    return tcsetattr(fd, TCSANOW, &t);
}

static pid_t delayed_write(int fd, int close_a, int close_b, unsigned ticks,
                           const char *data, unsigned n)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (close_a >= 0)
            close(close_a);
        if (close_b >= 0)
            close(close_b);
        maux_poll(0, now_ticks() + (unsigned long)ticks);
        if (fd >= 0 && data && n)
            write(fd, data, n);
        _exit(0);
    }
    return pid;
}

static void on_int(int sig)
{
    got_sig = (sig_atomic_t)sig;
}

static void t_empty_master(void)
{
    int m, s, r;
    short got;
    unsigned long t0, t1, s0, ds, dt;
    char b[8];

    check(open_pair(&m, &s), "empty master: open pair");
    check(set_mode(s, 1, 1, 1) == 0, "empty master: canonical mode");
    check(nb(m, 1), "empty master: master nonblock");

    errno = 0;
    r = maux_poll(MAUX_POLL_FD(m), now_ticks());
    check(r == 0, "empty master: raw poll not ready");

    errno = 0;
    r = poll1(m, POLLIN, 0, &got);
    check(r == 0 && got == 0, "empty master: poll(0) not ready");

    errno = 0;
    r = read(m, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "empty master: read EAGAIN");

    s0 = sys_calls();
    t0 = now_ticks();
    errno = 0;
    r = poll1(m, POLLIN, 200, &got);
    t1 = now_ticks();
    dt = t1 - t0;
    ds = sys_calls() - s0;
    check(r == 0 && got == 0, "empty master: 200ms timeout returns 0");
    check(dt >= 10 && dt <= 80, "empty master: timeout sleeps real ticks");
    budget("empty master: no busy loop", ds < 20 + dt * 2, ds, dt);
    close(m);
    close(s);
}

static void t_pending_drain(void)
{
    int m, s, r;
    short got;
    char b[16];
    static const char msg[] = "out!";

    check(open_pair(&m, &s), "pending: open pair");
    check(nb(m, 1), "pending: master nonblock");
    check(write(s, msg, 4) == 4, "pending: slave writes 4");
    r = maux_poll(MAUX_POLL_FD(m), now_ticks());
    check(r == MAUX_POLL_FD(m), "pending: raw poll ready");
    r = poll1(m, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "pending: poll ready POLLIN");
    errno = 0;
    r = read(m, b, sizeof b);
    check(r == 4 && memcmp(b, msg, 4) == 0, "pending: read bytes");
    errno = 0;
    r = read(m, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "drained: read EAGAIN");
    r = maux_poll(MAUX_POLL_FD(m), now_ticks());
    check(r == 0, "drained: raw poll not ready");
    r = poll1(m, POLLIN, 0, &got);
    check(r == 0 && got == 0, "drained: poll not ready");
    close(m);
    close(s);
}

static void t_canonical(void)
{
    int m, s, r;
    short got;
    char b[16];
    static const char abc[] = "abc\x8d";
    static const char cr[] = "c\x8d";

    check(open_pair(&m, &s), "canonical: open pair");
    check(set_mode(s, 1, 1, 1) == 0, "canonical: canonical mode");
    check(nb(s, 1), "canonical: slave nonblock");

    check(write(m, "ab", 2) == 2, "canonical: partial line");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 0 && got == 0, "canonical: uncommitted not ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "canonical: uncommitted read EAGAIN");
    r = maux_poll(MAUX_POLL_FD(s), now_ticks());
    check(r == 0, "canonical: uncommitted raw not ready");

    check(write(m, cr, 2) == 2, "canonical: commit newline");
    r = maux_poll(MAUX_POLL_FD(s), now_ticks());
    check(r == MAUX_POLL_FD(s), "canonical: committed raw ready");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "canonical: committed poll ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 4 && memcmp(b, abc, 4) == 0, "canonical: line bytes");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "canonical: drained EAGAIN");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 0 && got == 0, "canonical: drained not ready");

    check(write(m, "xy\x04", 3) == 3, "canonical: ^D mid-line");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "canonical: ^D commits ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 2 && memcmp(b, "xy", 2) == 0, "canonical: ^D data bytes");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "canonical: ^D drained EAGAIN");

    check(write(m, "\x04", 1) == 1, "canonical: empty-line ^D");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "canonical: EOF ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 0, "canonical: EOF read 0");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 0 && got == 0, "canonical: EOF consumed not ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "canonical: post-EOF EAGAIN");
    close(m);
    close(s);
}

static void t_raw_and_clamp(void)
{
    int m, s, r;
    short got;
    char b[16];

    check(open_pair(&m, &s), "raw: open pair");
    check(set_mode(s, 0, 0, 0) == 0, "raw: raw mode");
    check(nb(s, 1), "raw: slave nonblock");

    check(write(m, "zz", 2) == 2, "raw: write without newline");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "raw: immediate ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 2 && memcmp(b, "zz", 2) == 0, "raw: read bytes");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "raw: drained EAGAIN");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 0 && got == 0, "raw: drained not ready");

    /* A2-1687: raw read leaves PTY_CMT non-zero; going canonical must clamp
     * it to the bytes actually queued, or the slave reports false readiness. */
    check(write(m, "xy", 2) == 2, "raw: stale-CMT write");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "raw: stale-CMT ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 2 && memcmp(b, "xy", 2) == 0, "raw: stale-CMT consume");
    check(set_mode(s, 1, 1, 1) == 0, "raw->canonical: mode");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 0 && got == 0, "raw->canonical: clamp no false ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "raw->canonical: clamp read EAGAIN");
    close(m);
    close(s);
}

static void t_final_close(void)
{
    int m, s, r;
    short got;
    char b[16];

    /* master EOF with no queued bytes */
    check(open_pair(&m, &s), "closeA: open pair");
    check(nb(m, 1), "closeA: master nonblock");
    close(s);
    r = maux_poll(MAUX_POLL_FD(m), now_ticks());
    check(r == MAUX_POLL_FD(m), "closeA: raw EOF ready");
    r = poll1(m, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeA: poll EOF POLLIN");
    errno = 0;
    r = read(m, b, sizeof b);
    check(r == 0, "closeA: read EOF 0");
    r = poll1(m, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeA: EOF stays ready");
    close(m);

    /* master EOF with queued bytes from the slave */
    check(open_pair(&m, &s), "closeB: open pair");
    check(nb(m, 1), "closeB: master nonblock");
    check(write(s, "Q!", 2) == 2, "closeB: queue bytes");
    close(s);
    r = maux_poll(MAUX_POLL_FD(m), now_ticks());
    check(r == MAUX_POLL_FD(m), "closeB: raw ready with queued bytes");
    r = poll1(m, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeB: poll ready with queued bytes");
    errno = 0;
    r = read(m, b, sizeof b);
    check(r == 2 && memcmp(b, "Q!", 2) == 0, "closeB: queued bytes preserved");
    r = poll1(m, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeB: EOF ready after drain");
    errno = 0;
    r = read(m, b, sizeof b);
    check(r == 0, "closeB: EOF 0 after drain");
    close(m);

    /* slave EOF with no queued bytes */
    check(open_pair(&m, &s), "closeC: open pair");
    check(set_mode(s, 1, 1, 1) == 0, "closeC: canonical mode");
    check(nb(s, 1), "closeC: slave nonblock");
    close(m);
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeC: poll EOF ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 0, "closeC: read EOF 0");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeC: EOF stays ready");
    close(s);

    /* slave EOF with committed queued bytes (canonical) */
    check(open_pair(&m, &s), "closeD: open pair");
    check(set_mode(s, 1, 1, 1) == 0, "closeD: canonical mode");
    check(nb(s, 1), "closeD: slave nonblock");
    check(write(m, "ln\x8d", 3) == 3, "closeD: queue committed line");
    close(m);
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeD: poll ready with committed bytes");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 3 && memcmp(b, "ln\x8d", 3) == 0, "closeD: committed bytes preserved");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeD: EOF ready after committed drain");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 0, "closeD: EOF 0 after committed drain");
    close(s);

    /* slave EOF with queued bytes in raw mode */
    check(open_pair(&m, &s), "closeE: open pair");
    check(set_mode(s, 0, 0, 0) == 0, "closeE: raw mode");
    check(nb(s, 1), "closeE: slave nonblock");
    check(write(m, "zz", 2) == 2, "closeE: queue raw bytes");
    close(m);
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeE: raw poll ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 2 && memcmp(b, "zz", 2) == 0, "closeE: raw bytes preserved");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeE: raw EOF ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 0, "closeE: raw EOF 0");
    close(s);

    /* uncommitted canonical bytes are not delivered on final close */
    check(open_pair(&m, &s), "closeF: open pair");
    check(set_mode(s, 1, 1, 1) == 0, "closeF: canonical mode");
    check(nb(s, 1), "closeF: slave nonblock");
    check(write(m, "ab", 2) == 2, "closeF: queue partial line");
    close(m);
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "closeF: final close ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 0, "closeF: partial line not delivered, EOF 0");
    close(s);
}

static void t_pipe_hup(void)
{
    int p[2], r;
    short got;
    char b[8];

    check(pipe(p) == 0, "pipeshup: pipe with data");
    check(nb(p[0], 1), "pipeshup: read nonblock");
    check(write(p[1], "ab", 2) == 2, "pipeshup: queue data");
    close(p[1]);
    r = poll1(p[0], POLLIN, 0, &got);
    check(r == 1 && got == (POLLIN | POLLHUP), "pipeshup: queued data HUP");
    errno = 0;
    r = read(p[0], b, sizeof b);
    check(r == 2 && memcmp(b, "ab", 2) == 0, "pipeshup: data preserved");
    r = poll1(p[0], POLLIN, 0, &got);
    check(r == 1 && got == (POLLIN | POLLHUP), "pipeshup: EOF HUP after drain");
    errno = 0;
    r = read(p[0], b, sizeof b);
    check(r == 0, "pipeshup: EOF 0 after drain");
    close(p[0]);

    check(pipe(p) == 0, "pipeshup: pipe empty");
    check(nb(p[0], 1), "pipeshup: empty read nonblock");
    close(p[1]);
    r = poll1(p[0], POLLIN, 0, &got);
    check(r == 1 && got == (POLLIN | POLLHUP), "pipeshup: empty HUP");
    errno = 0;
    r = read(p[0], b, sizeof b);
    check(r == 0, "pipeshup: empty EOF 0");
    close(p[0]);
}

static void t_timeouts_raw_signal(void)
{
    int p[2], q[2], r;
    short got;
    char b[8];
    unsigned long t0, t1, s0, ds, dt;
    unsigned i;
    pid_t pid;
    int st;
    pid_t parent = getpid();

    check(pipe(p) == 0, "timeout: pipe");
    check(nb(p[0], 1), "timeout: read nonblock");

    t0 = now_ticks();
    r = poll1(p[0], POLLIN, 0, &got);
    t1 = now_ticks();
    check(r == 0 && got == 0 && (t1 - t0) <= 2, "poll timeout=0 immediate");

    s0 = sys_calls();
    t0 = now_ticks();
    r = poll1(p[0], POLLIN, 200, &got);
    t1 = now_ticks();
    dt = t1 - t0;
    ds = sys_calls() - s0;
    check(r == 0 && got == 0, "poll finite timeout returns 0");
    check(dt >= 10 && dt <= 80, "poll finite timeout ticks");
    budget("poll finite no busy loop", ds < 20 + dt * 2, ds, dt);

    /* finite timeout wakes early on child write */
    pid = delayed_write(p[1], p[0], -1, 12, "W", 1);
    close(p[1]);
    s0 = sys_calls();
    t0 = now_ticks();
    r = poll1(p[0], POLLIN, 3000, &got);
    t1 = now_ticks();
    dt = t1 - t0;
    ds = sys_calls() - s0;
    check(r == 1 && (got & POLLIN), "poll finite early wake");
    check(dt >= 8 && dt < 150, "poll finite wake timing");
    budget("poll finite wake no busy loop", ds < 20 + dt * 2, ds, dt);
    errno = 0;
    r = read(p[0], b, 1);
    check(r == 1 && b[0] == 'W', "poll finite wake byte");
    waitpid(pid, &st, 0);
    close(p[0]);

    /* indefinite (-1) wait wakes on child write */
    check(pipe(q) == 0, "indef: pipe");
    pid = delayed_write(q[1], q[0], -1, 15, "I", 1);
    close(q[1]);
    s0 = sys_calls();
    t0 = now_ticks();
    r = poll1(q[0], POLLIN, -1, &got);
    t1 = now_ticks();
    dt = t1 - t0;
    ds = sys_calls() - s0;
    check(r == 1 && (got & POLLIN), "poll(-1) indefinite wake");
    check(dt >= 10 && dt < 150, "poll(-1) wake timing");
    budget("poll(-1) no busy loop", ds < 20 + dt * 2, ds, dt);
    errno = 0;
    r = read(q[0], b, 1);
    check(r == 1 && b[0] == 'I', "poll(-1) wake byte");
    waitpid(pid, &st, 0);
    close(q[0]);

    /* raw maux_poll mask=0: one tick and longer, genuine sleeps */
    s0 = sys_calls();
    t0 = now_ticks();
    r = maux_poll(0, t0 + 1UL);
    t1 = now_ticks();
    dt = t1 - t0;
    ds = sys_calls() - s0;
    check(r == 0 && dt >= 1 && dt <= 5, "raw mask=0 1-tick");
    budget("raw mask=0 1-tick no busy loop", ds < 15, ds, dt);

    s0 = sys_calls();
    t0 = now_ticks();
    r = maux_poll(0, t0 + 20UL);
    t1 = now_ticks();
    dt = t1 - t0;
    ds = sys_calls() - s0;
    check(r == 0 && dt >= 19 && dt <= 30, "raw mask=0 20-tick");
    budget("raw mask=0 20-tick no busy loop", ds < 20 + dt * 2, ds, dt);

    /* repeated lost-wakeup stress: 3 child writes, each wakes blocked poll */
    for (i = 0; i < 3; ++i) {
        char ch = (char)('A' + i);
        check(pipe(q) == 0, "repeat: pipe");
        pid = delayed_write(q[1], q[0], -1, 8, &ch, 1);
        close(q[1]);
        t0 = now_ticks();
        r = poll1(q[0], POLLIN, 3000, &got);
        t1 = now_ticks();
        dt = t1 - t0;
        check(r == 1 && (got & POLLIN) && dt >= 5 && dt < 150,
              "repeat: wake no lost wakeup");
        errno = 0;
        r = read(q[0], b, 1);
        check(r == 1 && b[0] == ch, "repeat: byte");
        waitpid(pid, &st, 0);
        close(q[0]);
    }

    /* SIGINT interrupts poll(-1) on an empty pipe with writer still open */
    got_sig = 0;
    check(signal(SIGINT, on_int) != SIG_ERR, "signal: install handler");
    check(pipe(q) == 0, "signal: pipe");
    pid = fork();
    if (pid == 0) {
        close(q[0]);
        close(q[1]);
        maux_poll(0, now_ticks() + 12UL);
        kill(parent, SIGINT);
        _exit(0);
    }
    t0 = now_ticks();
    errno = 0;
    r = poll1(q[0], POLLIN, -1, &got);
    t1 = now_ticks();
    dt = t1 - t0;
    check(r == -1 && errno == EINTR && maux_oserror() == MAUX_ERR_INTR &&
          got_sig == SIGINT && dt >= 6 && dt < 150,
          "signal: poll(-1) EINTR + handler");
    waitpid(pid, &st, 0);
    close(q[0]);
    close(q[1]);

    /* SIGINT interrupts raw maux_poll with an armed long deadline */
    got_sig = 0;
    pid = fork();
    if (pid == 0) {
        maux_poll(0, now_ticks() + 12UL);
        kill(parent, SIGINT);
        _exit(0);
    }
    s0 = sys_calls();
    t0 = now_ticks();
    errno = 0;
    r = maux_poll(0, t0 + 600UL);
    t1 = now_ticks();
    dt = t1 - t0;
    ds = sys_calls() - s0;
    check(r == -1 && errno == EINTR && maux_oserror() == MAUX_ERR_INTR &&
          got_sig == SIGINT && dt >= 6 && dt < 150,
          "signal: raw maux_poll EINTR + handler");
    budget("signal: raw no busy loop", ds < 20 + dt * 2, ds, dt);
    waitpid(pid, &st, 0);
    signal(SIGINT, SIG_DFL);
}

static void t_mixed_ready(void)
{
    int p[2], m, s, nullfd, r;
    short got;
    struct pollfd f[5], bad;
    unsigned char mask, want;
    char b[8];
    pid_t pid;
    int st;
    unsigned long t0, t1, dt;

    check(pipe(p) == 0, "mixed: pipe");
    check(open_pair(&m, &s), "mixed: pty pair");
    check(set_mode(s, 1, 1, 1) == 0, "mixed: canonical mode");
    nullfd = open("/dev/null", O_RDONLY);
    check(nullfd >= 0 && nullfd < 8, "mixed: /dev/null fd<8");
    check(p[0] < 8 && p[1] < 8 && m < 8 && s < 8, "mixed: all fds<8");

    check(write(p[1], "P", 1) == 1, "mixed: pipe data");
    check(write(s, "T", 1) == 1, "mixed: pty master data");

    mask = (unsigned char)(MAUX_POLL_FD(p[0]) | MAUX_POLL_FD(m) |
                           MAUX_POLL_FD(s) | MAUX_POLL_FD(nullfd));
    want = (unsigned char)(MAUX_POLL_FD(p[0]) | MAUX_POLL_FD(m) |
                           MAUX_POLL_FD(nullfd));
    r = maux_poll(mask, now_ticks());
    check(r == (int)want, "mixed: raw mask exact ready bits");

    f[0].fd = p[0]; f[0].events = POLLIN; f[0].revents = 0;
    f[1].fd = m;    f[1].events = POLLIN; f[1].revents = 0;
    f[2].fd = s;    f[2].events = POLLIN; f[2].revents = 0;
    f[3].fd = nullfd; f[3].events = POLLIN; f[3].revents = 0;
    f[4].fd = -1;   f[4].events = POLLIN; f[4].revents = 0;
    r = poll(f, 5, 0);
    check(r == 3 && f[0].revents == POLLIN && f[1].revents == POLLIN &&
          f[2].revents == 0 && f[3].revents == POLLIN && f[4].revents == 0,
          "mixed: pollfd exact revents");

    bad.fd = 25; bad.events = POLLIN; bad.revents = 0;
    r = poll(&bad, 1, 0);
    check(r == 1 && bad.revents == POLLNVAL, "mixed: closed fd POLLNVAL");

    errno = 0;
    check(read(p[0], b, 1) == 1 && b[0] == 'P', "mixed: drain pipe");
    errno = 0;
    check(read(m, b, 1) == 1 && b[0] == 'T', "mixed: drain pty");
    r = maux_poll(mask, now_ticks());
    check(r == MAUX_POLL_FD(nullfd), "mixed: null ready only after drains");

    close(nullfd);
    mask = (unsigned char)(MAUX_POLL_FD(p[0]) | MAUX_POLL_FD(m) | MAUX_POLL_FD(s));
    r = maux_poll(mask, now_ticks());
    check(r == 0, "mixed: no ready after drain");
    f[3].fd = s; f[3].events = POLLIN; f[3].revents = 0;
    r = poll(f, 4, 0);
    check(r == 0 && f[0].revents == 0 && f[1].revents == 0 &&
          f[2].revents == 0 && f[3].revents == 0,
          "mixed: pollfd no ready after drain");

    pid = delayed_write(p[1], -1, -1, 10, "X", 1);
    t0 = now_ticks();
    r = poll(f, 3, 3000);
    t1 = now_ticks();
    dt = t1 - t0;
    check(r == 1 && (f[0].revents & POLLIN) && f[1].revents == 0 &&
          f[2].revents == 0, "mixed: selective wake pipe only");
    check(dt >= 6 && dt < 150, "mixed: wake timing");
    errno = 0;
    check(read(p[0], b, 1) == 1 && b[0] == 'X', "mixed: wake byte");
    waitpid(pid, &st, 0);

    close(p[0]);
    close(p[1]);
    close(m);
    close(s);
}

static void t_pty_wake(void)
{
    int m, s, r;
    short got;
    char b[16];
    unsigned long t0, t1, dt;
    pid_t pid;
    int st;

    /* slave -> master wake after a genuine sleep */
    check(open_pair(&m, &s), "ptywake A: open pair");
    check(set_mode(s, 1, 1, 1) == 0, "ptywake A: canonical");
    pid = delayed_write(s, m, -1, 10, "hi\x8d", 3);
    close(s);
    t0 = now_ticks();
    r = poll1(m, POLLIN, 3000, &got);
    t1 = now_ticks();
    dt = t1 - t0;
    check(r == 1 && got == POLLIN, "ptywake A: master woken");
    check(dt >= 6 && dt < 150, "ptywake A: timing");
    errno = 0;
    r = read(m, b, sizeof b);
    check(r == 3 && memcmp(b, "hi\x8d", 3) == 0, "ptywake A: data");
    r = poll1(m, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "ptywake A: EOF ready after child close");
    errno = 0;
    r = read(m, b, sizeof b);
    check(r == 0, "ptywake A: EOF 0");
    waitpid(pid, &st, 0);
    close(m);

    /* master -> slave wake, ending with master final close and committed data */
    check(open_pair(&m, &s), "ptywake B: open pair");
    check(set_mode(s, 1, 1, 1) == 0, "ptywake B: canonical");
    pid = delayed_write(m, s, -1, 10, "yo\x8d", 3);
    close(m);
    t0 = now_ticks();
    r = poll1(s, POLLIN, 3000, &got);
    t1 = now_ticks();
    dt = t1 - t0;
    check(r == 1 && got == POLLIN, "ptywake B: slave woken");
    check(dt >= 6 && dt < 150, "ptywake B: timing");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 3 && memcmp(b, "yo\x8d", 3) == 0, "ptywake B: data");
    r = poll1(s, POLLIN, 0, &got);
    check(r == 1 && got == POLLIN, "ptywake B: EOF ready");
    errno = 0;
    r = read(s, b, sizeof b);
    check(r == 0, "ptywake B: EOF 0");
    waitpid(pid, &st, 0);
    close(s);
}

static void t_console_keys(void)
{
    int r;
    short got;
    char b[16];

    check(nb(0, 1), "console: nonblock on");
    errno = 0;
    r = read(0, b, sizeof b);
    check(r == -1 && errno == EAGAIN, "console: empty nonblock EAGAIN");
    r = poll1(0, POLLIN, 0, &got);
    check(r == 0 && got == 0, "console: poll(0) not ready");
    r = maux_poll(MAUX_POLL_FD(0), now_ticks());
    check(r == 0, "console: raw poll not ready");

    puts("TYPE>");
    r = poll1(0, POLLIN, 30000, &got);
    check(r == 1 && got == POLLIN, "console: key arrival wakes poll");
    errno = 0;
    r = read(0, b, sizeof b);
    check(r == 4 && memcmp(b, "abc\n", 4) == 0, "console: key line bytes");
    r = poll1(0, POLLIN, 0, &got);
    check(r == 0 && got == 0, "console: drained not ready");
    r = poll1(1, POLLOUT, 0, &got);
    check(r == 1 && got == POLLOUT, "console: stdout writable");
    check(nb(0, 0), "console: nonblock off");
}

int main(void)
{
    struct maux_kstat_sys k;

    total = failed = 0;
    if (maux_kstat_sys(&k) < 0) {
        printf("FAIL kstat syscall errno=%d\n", errno);
        printf("PTYCONTRACT 0/1 END\n");
        return 1;
    }
    printf("PTYC start %lu sys\n", k.syscalls);

    t_empty_master();
    t_pending_drain();
    t_canonical();
    t_raw_and_clamp();
    t_final_close();
    t_pipe_hup();
    t_timeouts_raw_signal();
    t_mixed_ready();
    t_pty_wake();
    t_console_keys();

    printf("PTYCONTRACT %u/%u %s END\n", total - failed, total,
           failed ? "FAIL" : "PASS");
    return failed ? 1 : 0;
}

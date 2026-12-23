/* ksockt: the kernel's chip sockets (A2-982) against sim.c --w5100-net, which picks the peer
 * by port. A HOST test program, not installed on any card.
 *
 *   ksockt test N     the checks; the source port sends N bytes
 *   ksockt server     the listener checks; sim.c --w5100-clients 7
 *   ksockt nodev      without a chip: opening says ENODEV
 *   ksockt nosys      with only a CoGS: its driver answers ENOSYS
 *   ksockt free       all four chip sockets can be opened (nothing was left behind)
 *   ksockt kill CMD.. spawn CMD directly, wait for its first stdout line (or 15 s),
 *                     kill it, then require four free sockets before the reap (A2-989/A2-3085/A2-3473)
 *   ksockt mark N     a cycle mark, around a command a script times (A2-992)
 *   ksockt rx|tx N    move N bytes through a socket, between two cycle marks
 *   ksockt brx|btx N  the same through a broker process and a pipe
 *   ksockt stress N   N spawn/kill/connect/disconnect cycles with immediate reclaim (A2-3085/A2-3473)
 *   ksockt hold       open all four chip sockets, write "R" on fd 1, then sleep (stress)
 *   ksockt wait       write "R" on fd 1 while holding inherited fds, then sleep (stress) */
#include <errno.h>
#include <fcntl.h>
#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MARK(v) (*(volatile unsigned char *)0xC0FF = (v))       /* sim.c prints the cycle */

static const unsigned char peer[4] = {203, 0, 113, 1};
static unsigned char buf[4096];
static unsigned checks, bad;

static void ok(int cond, const char *name)
{
    ++checks;
    if (!cond) {
        ++bad;
        printf("FAIL %s errno=%d\n", name, errno);
    }
}

static short wait_for(int fd, short events, int ms)
{
    struct pollfd p;
    p.fd = fd;
    p.events = events;
    p.revents = 0;
    return poll(&p, 1, ms) > 0 ? p.revents : 0;
}

static int tcp(unsigned port)
{
    return ksock_open(KSOCK_TCP, peer, port, 0);
}

static int connected(unsigned port)
{
    int fd = tcp(port);
    if (fd >= 0 && !(wait_for(fd, POLLOUT, 3000) & POLLOUT))
        printf("FAIL no connection to port %u errno=%d\n", port, errno);
    return fd;
}

static void nonblock(int fd, int on)
{
    ok(fcntl(fd, F_SETFL, on ? O_NONBLOCK : 0) == 0, "fcntl");
}

static unsigned char pattern(unsigned i)
{
    return (unsigned char)(i * 7u + (i >> 8));
}

static int write_all(int fd, const unsigned char *p, unsigned n)
{
    while (n) {
        int k = write(fd, p, n);
        if (k <= 0)
            return -1;
        p += k;
        n -= (unsigned)k;
    }
    return 0;
}

static void reap(pid_t pid)
{
    int status = -1;
    ok(pid > 0 && waitpid(pid, &status, 0) == pid && status == 0, "child");
}

static void t_echo(void)
{
    int fd = tcp(7), n;
    ok(fd >= 3, "open");
    ok(wait_for(fd, POLLOUT, 3000) & POLLOUT, "connect");
    ok(ksock_status(fd) & KSOCK_CONN, "connected");
    nonblock(fd, 1);
    n = read(fd, buf, 10);
    ok(n == -1 && errno == EAGAIN, "read EAGAIN");
    nonblock(fd, 0);
    ok(write(fd, "hello, chip", 11) == 11, "write");
    ok(wait_for(fd, POLLIN, 2000) == POLLIN, "poll in");
    n = read(fd, buf, sizeof buf);
    ok(n == 11 && !memcmp(buf, "hello, chip", 11), "echo");
    ok(write(fd, "x", 1) == 1, "write 1");
    n = read(fd, buf, sizeof buf);      /* has to sleep for it */
    ok(n == 1 && buf[0] == 'x', "blocking read");
    ok(wait_for(fd, POLLIN, 200) == 0, "poll times out");
    ok(wait_for(fd, POLLIN | POLLOUT, 0) == POLLOUT, "poll out only");
    ok(lseek(fd, 0, SEEK_CUR) == -1, "no seek");
    ok(close(fd) == 0, "close");
    ok(ksock_status(fd) == -1, "closed status");
    ok(ksock_status(1) == -1, "not a socket");
}

static void t_source(unsigned total)
{
    int fd = tcp(19), n, largest = 0;
    unsigned got = 0, wrong = 0, i;
    ok(wait_for(fd, POLLIN, 3000) & POLLIN, "source");
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        for (i = 0; i < (unsigned)n; ++i)
            if (buf[i] != pattern(got + i))
                ++wrong;
        got += (unsigned)n;
        if (n > largest)
            largest = n;
    }
    ok(n == 0, "end of stream");
    ok(got == total, "all of it");
    ok(!wrong, "byte exact");
    ok(largest == 512, "bounded read");
    ok(wait_for(fd, POLLIN, 100) == (POLLIN | POLLHUP), "hang-up");
    close(fd);
}

/* the same from a child: the bytes must land in the caller's bank, whichever it is */
static void t_child_source(unsigned total)
{
    pid_t pid = fork();
    if (pid == 0) {
        unsigned before = bad;
        t_source(total);
        _exit(bad != before);
    }
    reap(pid);
}

static void t_failures(void)
{
    int fd = tcp(1), n;
    ok(wait_for(fd, POLLOUT, 3000) & POLLERR, "refused");
    n = read(fd, buf, 1);
    ok(n == -1 && errno == EIO, "refused read");
    n = write(fd, buf, 1);
    ok(n == -1 && errno == EIO, "refused write");
    close(fd);
    fd = tcp(2);
    ok(wait_for(fd, POLLOUT, 5000) & POLLERR, "timeout");
    ok(ksock_status(fd) & KSOCK_TIMEO, "timeout says so");
    close(fd);
}

static void t_send(void)
{
    int fd = connected(3), n;
    unsigned i;
    for (i = 0; i < sizeof buf; ++i)   /* the sim sums what it takes: a known buffer */
        buf[i] = pattern(i);
    nonblock(fd, 1);
    ok(write(fd, buf, 100) == 100, "first send");
    n = write(fd, buf, 100);
    ok(n == -1 && errno == EAGAIN, "send not yet acknowledged");
    ok(!(wait_for(fd, POLLOUT, 0) & POLLOUT), "not writable meanwhile");
    nonblock(fd, 0);
    ok(write(fd, buf, 100) == 100, "blocking send");
    close(fd);
    fd = connected(9);
    ok(write(fd, buf, sizeof buf) == (int)sizeof buf, "4 KiB write");
    close(fd);
}

static void t_udp(void)
{
    int fd = ksock_open(KSOCK_UDP, peer, 7, 1234), n;
    unsigned i;
    ok(fd >= 3, "udp open");
    for (i = 0; i < 600; ++i)
        buf[i] = pattern(i);
    ok(write(fd, buf, 100) == 100, "udp send");
    memset(buf + 1000, 0, 200);
    n = read(fd, buf + 1000, 500);
    ok(n == 100 && !memcmp(buf, buf + 1000, 100), "udp echo");
    ok(write(fd, buf, 200) == 200, "udp send 2");
    ok(write(fd, buf + 200, 30) == 30, "udp send 3");
    n = read(fd, buf + 1000, 50);
    ok(n == 50 && !memcmp(buf, buf + 1000, 50), "udp truncates");
    n = read(fd, buf + 1000, 500);
    ok(n == 30 && !memcmp(buf + 200, buf + 1000, 30), "udp next datagram");
    /* A2-1296: a datagram goes whole up to the driver's UDP cap (2048:
     * a2flash DATA is 1034); past it, refused whole. */
    n = write(fd, buf, 1034);
    ok(n == 1034, "udp 1034 send");
    memset(buf + 1500, 0, 200);
    n = read(fd, buf + 1500, 1200);
    ok(n == 1034 && !memcmp(buf, buf + 1500, 1034), "udp 1034 echo whole");
    n = write(fd, buf, 2049);
    ok(n == -1 && errno == EINVAL, "udp too long");
    nonblock(fd, 1);
    n = read(fd, buf + 1000, 500);
    ok(n == -1 && errno == EAGAIN, "udp EAGAIN");
    close(fd);
}

static void t_limits(void)
{
    int fd[4], i, five;
    pid_t pid;
    for (i = 0; i < 4; ++i)
        fd[i] = connected(7);
    ok(fd[0] >= 0 && fd[1] >= 0 && fd[2] >= 0 && fd[3] >= 0, "four sockets");
    five = tcp(7);
    ok(five == -1 && errno == EMFILE, "no fifth");
    for (i = 0; i < 4; ++i)
        close(fd[i]);
    /* a child's close leaves the parent's descriptor working */
    fd[0] = connected(7);
    pid = fork();
    if (pid == 0) {
        close(fd[0]);
        _exit(0);
    }
    reap(pid);
    ok(write(fd[0], "kept", 4) == 4 && read(fd[0], buf, sizeof buf) == 4, "shared socket");
    close(fd[0]);
    /* a process that exits without closing gives its sockets back */
    pid = fork();
    if (pid == 0) {
        for (i = 0; i < 4; ++i)
            if (connected(7) < 0)
                _exit(1);
        _exit(0);
    }
    reap(pid);
    for (i = 0; i < 4; ++i)
        fd[i] = connected(7);
    ok(fd[0] >= 0 && fd[1] >= 0 && fd[2] >= 0 && fd[3] >= 0, "reclaimed at exit");
    for (i = 0; i < 4; ++i)
        close(fd[i]);
    /* and one killed while it sleeps in a read: the descriptors go at the reap */
    pid = fork();
    if (pid == 0) {
        for (i = 0; i < 4; ++i)
            fd[i] = connected(7);
        read(fd[3], buf, 1);            /* nothing will come */
        _exit(3);
    }
    sleep(2);
    ok(kill(pid, SIGKILL) == 0, "kill");
    /* A2-3473: the forced kill closes the fds in syscall context, so the
     * slots are free before this parent reaps the zombie. */
    for (i = 0; i < 4; ++i)
        fd[i] = connected(7);
    ok(fd[0] >= 0 && fd[1] >= 0 && fd[2] >= 0 && fd[3] >= 0, "reclaimed after kill");
    for (i = 0; i < 4; ++i)
        close(fd[i]);
    {
        int status = 0;
        ok(waitpid(pid, &status, 0) == pid && status != 0 && status != (3 << 8), "killed");
    }
}

/* ---------------------------------------------------------------- listeners (A2-986) */

/* what client k sends (sim.c): read it, check it, send it back; then it closes */
static int serve(int fd, unsigned k)
{
    unsigned len = 40 + 10 * (k % 8), got = 0, i, wrong = 0;
    int n;
    while (got < len && (n = read(fd, buf + got, len - got)) > 0)
        got += (unsigned)n;
    for (i = 0; i < got; ++i)
        if (buf[i] != (unsigned char)(k * 31u + i * 7u))
            ++wrong;
    if (write(fd, buf, got) != (int)got)
        return 0;
    return got == len && !wrong && read(fd, buf, 1) == 0;
}

static int four_free(const char *name)
{
    int fd[4], i, n = 0;
    for (i = 0; i < 4; ++i)
        n += (fd[i] = connected(7)) >= 0;
    ok(n == 4, name);
    for (i = 0; i < 4; ++i)
        close(fd[i]);
    return n == 4;
}

static void t_listen(void)
{
    int l, fd, c[3], i, n;
    unsigned got;
    ok(ksock_listen(0) == -1 && errno == EINVAL, "no port 0");
    l = ksock_listen(7777);
    ok(l >= 3, "listen");
    nonblock(l, 1);
    fd = ksock_accept(l);
    ok(fd == -1 && errno == EAGAIN, "accept EAGAIN");
    nonblock(l, 0);
    n = read(l, buf, 1);
    ok(n == -1 && errno == EINVAL, "no read on a listener");
    n = write(l, buf, 1);
    ok(n == -1 && errno == EINVAL, "no write on a listener");
    ok(wait_for(l, POLLIN, 3000) == POLLIN, "poll listener");
    c[0] = ksock_accept(l);
    ok(c[0] >= 3 && c[0] != l, "accept");
    ok(ksock_status(c[0]) & KSOCK_CONN, "accepted is connected");
    fd = ksock_accept(c[0]);
    ok(fd == -1 && errno == EINVAL, "no accept on a connection");
    ok(serve(c[0], 0), "client 0");
    close(c[0]);
    c[0] = ksock_accept(l);                 /* has to wait for it */
    ok(c[0] >= 3 && serve(c[0], 1), "blocking accept");
    close(c[0]);
    /* three held and the listener: all four sockets */
    for (i = 0; i < 3; ++i)
        c[i] = ksock_accept(l);
    ok(c[0] >= 0 && c[1] >= 0 && c[2] >= 0, "three at once");
    fd = tcp(7);
    ok(fd == -1 && errno == EMFILE, "the listener holds the fourth");
    fd = ksock_accept(l);                   /* which now becomes a connection */
    ok(fd >= 0, "fourth connection");
    ok(wait_for(l, POLLIN, 500) == 0, "deaf with four open");
    ok(serve(c[0], 2), "client 2");
    close(c[0]);
    ok(wait_for(l, POLLIN, 3000) == POLLIN, "listening again");
    c[0] = ksock_accept(l);
    ok(c[0] >= 0, "accept after a close");
    ok(serve(c[1], 3), "client 3");
    ok(serve(c[2], 4), "client 4");
    ok(serve(fd, 5), "client 5");
    ok(serve(c[0], 6), "client 6");
    close(fd);
    for (i = 0; i < 3; ++i)
        close(c[i]);
    ok(close(l) == 0, "close listener");
    fd = ksock_accept(l);
    ok(fd == -1 && errno == EINVAL, "closed listener");

    l = ksock_listen(7778);                 /* the first attempt dies in its handshake */
    fd = ksock_accept(l);
    ok(fd >= 0 && serve(fd, 7), "after a failed handshake");
    close(fd);
    close(l);

    l = ksock_listen(7779);                 /* a client that sends and is gone */
    ok(wait_for(l, POLLIN, 3000) == POLLIN, "came and left");
    fd = ksock_accept(l);
    for (got = 0; (n = read(fd, buf + got, sizeof buf - got)) > 0; got += (unsigned)n)
        ;
    ok(n == 0 && got == 40 && buf[1] == (unsigned char)(8u * 31u + 7u), "its bytes");
    close(fd);
    close(l);
    l = ksock_listen(7779);
    ok(l >= 0, "the port again");
    close(l);
}

static void t_listeners(void)
{
    int l[4], i, fd, status = 0;
    pid_t pid;
    for (i = 0; i < 4; ++i)
        l[i] = ksock_listen(7800 + i);
    ok(l[0] >= 0 && l[1] >= 0 && l[2] >= 0 && l[3] >= 0, "four listeners");
    fd = ksock_listen(7805);
    ok(fd == -1 && errno == EMFILE, "no fifth listener");
    for (i = 0; i < 4; ++i)
        close(l[i]);
    pid = fork();
    if (pid == 0) {                         /* exits holding two */
        _exit(ksock_listen(7800) < 0 || ksock_listen(7801) < 0);
    }
    reap(pid);
    four_free("listeners reclaimed at exit");
    pid = fork();
    if (pid == 0) {
        ksock_accept(ksock_listen(7800));   /* nobody will come */
        _exit(3);
    }
    sleep(2);
    ok(kill(pid, SIGKILL) == 0, "kill");
    four_free("listener reclaimed after kill");
    ok(waitpid(pid, &status, 0) == pid && status != 0 && status != (3 << 8), "killed in accept");
}

/* With 80STORE on, $0400-$07FF follows PAGE2, not RAMRD and RAMWRT: a copy that did not turn
 * it off would move the screen's bytes. $0600 of this process's bank is free memory. */
static void t_80store(void)
{
    volatile unsigned char *low = (volatile unsigned char *)0x0600;
    unsigned char on;
    int fd = connected(7), n;
    unsigned i, wrong = 0;
    for (i = 0; i < 100; ++i)
        low[i] = pattern(i);                /* 80STORE off: this bank's */
    *(volatile unsigned char *)0xC001 = 0;
    n = write(fd, (const void *)low, 100);
    on = *(volatile unsigned char *)0xC018;
    *(volatile unsigned char *)0xC000 = 0;
    ok(n == 100 && (on & 0x80), "80STORE write");
    n = read(fd, buf, sizeof buf);
    for (i = 0; i < 100; ++i)
        wrong += buf[i] != pattern(i);
    ok(n == 100 && !wrong, "80STORE write moved this bank's bytes");
    for (i = 0; i < 100; ++i) {
        low[i] = 0xEE;
        buf[i] = pattern(i + 3);
    }
    ok(write(fd, buf, 100) == 100, "80STORE echo");
    *(volatile unsigned char *)0xC001 = 0;
    n = read(fd, (void *)low, 100);
    on = *(volatile unsigned char *)0xC018;
    *(volatile unsigned char *)0xC000 = 0;
    ok(n == 100 && (on & 0x80), "80STORE read, and left on");
    for (i = 0, wrong = 0; i < 100; ++i)
        wrong += low[i] != pattern(i + 3);
    ok(!wrong, "80STORE read filled this bank");
    close(fd);
}

static void rx(unsigned total, int broker)
{
    int p[2], fd, n;
    unsigned got = 0;
    pid_t pid = 0;
    if (broker) {
        if (pipe(p) < 0)
            exit(1);
        pid = fork();
        if (pid != 0) {
            close(p[1]);
            while (got < total && (n = read(p[0], buf, sizeof buf)) > 0)
                got += (unsigned)n;
            MARK(2);
            printf("moved %u\n", got);
            reap(pid);
            return;
        }
        close(p[0]);
    }
    fd = tcp(19);
    wait_for(fd, POLLIN, 3000);
    MARK(1);
    if (broker) {
        while ((n = read(fd, buf, sizeof buf)) > 0)
            if (write_all(p[1], buf, (unsigned)n))
                _exit(1);
        _exit(0);
    }
    while (got < total && (n = read(fd, buf, sizeof buf)) > 0)
        got += (unsigned)n;
    MARK(2);
    printf("moved %u\n", got);
}

static void tx(unsigned total, int broker)
{
    int p[2], fd, n;
    unsigned left, k, i;
    pid_t pid = 0;
    for (i = 0; i < sizeof buf; ++i)
        buf[i] = pattern(i);
    if (broker) {
        if (pipe(p) < 0)
            exit(1);
        pid = fork();
        if (pid == 0) {
            close(p[1]);
            fd = connected(9);
            MARK(1);
            while ((n = read(p[0], buf, sizeof buf)) > 0)
                if (write_all(fd, buf, (unsigned)n))
                    _exit(1);
            MARK(2);
            _exit(0);
        }
        close(p[0]);
        fd = p[1];
    } else {
        fd = connected(9);
        MARK(1);
    }
    for (left = total; left; left -= k) {
        k = left > sizeof buf ? (unsigned)sizeof buf : left;
        if (write_all(fd, buf, k))
            break;
    }
    if (broker) {
        close(fd);
        reap(pid);
    } else
        MARK(2);
    printf("moved %u\n", total - left);
}

/* The inetd shape (A2-1498): a connection duplicated onto a child's stdio
 * through the spawn fd-actions, then the fd table and the chip sockets must
 * still work.  Before the OFT tag fix the spawn dup'd the socket into the
 * PTY master arm, a close never reached the chip (its four sockets stayed
 * taken) and later spawns wedged. */
static void t_wedge(void)
{
    unsigned char acts[7];
    char *argv[4];
    int fd = connected(7), pid;

    ok(fd >= 3, "wedge open");
    acts[0] = MAUX_FDACT_DUP; acts[1] = 0; acts[2] = (unsigned char)fd;
    acts[3] = MAUX_FDACT_DUP; acts[4] = 1; acts[5] = (unsigned char)fd;
    acts[6] = MAUX_FDACT_END;
    argv[0] = "ksockt"; argv[1] = "mark"; argv[2] = "77"; argv[3] = 0;
    pid = maux_spawn("/bin/ksockt", argv, acts, 0);
    ok(pid > 0, "spawn with the socket on stdio");
    reap(pid);
    argv[2] = "78";
    pid = maux_spawn("/bin/ksockt", argv, 0, 0);
    ok(pid > 0, "spawn again");
    reap(pid);
    close(fd);
    four_free("sockets free after the spawns");
}

/* A2-3085/A2-3473: spawn/kill/connect/disconnect stress.  A child writes "R"
 * on the pipe dup'd onto fd 1 once its sockets or inherited descriptors are
 * in place, so the parent kills it at a known point instead of racing a sleep.
 * Every cycle checks that a forced kill reclaims descriptors, OFT entries,
 * pipe slots and W5100 socket handles BEFORE the zombie is reaped, and that
 * all fds 3-7, the OFT/pipe counters and the bank pool return to the
 * post-warmup baseline.  The round parity delays half the kills one second
 * so both immediate and post-tick kill phases are exercised. */
static pid_t spawn_holder(const char *mode, int passfd, const char *label)
{
    unsigned char acts[7];
    char *argv[4], got = 0;
    int p[2], status = 0;
    pid_t pid;

    if (pipe(p) < 0) {
        ok(0, label);
        return -1;
    }
    acts[0] = MAUX_FDACT_DUP;
    acts[1] = 1;
    acts[2] = (unsigned char)p[1];
    if (passfd >= 0) {
        acts[3] = MAUX_FDACT_DUP;
        acts[4] = 3;
        acts[5] = (unsigned char)passfd;
        acts[6] = MAUX_FDACT_END;
    } else {
        acts[3] = MAUX_FDACT_END;
    }
    argv[0] = "ksockt";
    argv[1] = (char *)mode;
    argv[2] = 0;
    pid = maux_spawn("/bin/ksockt", argv, acts, 0);
    close(p[1]);
    if (pid > 0) {
        if (read(p[0], &got, 1) == 1 && got == 'R') {
            close(p[0]);
            ok(1, label);
            return pid;
        }
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        pid = -1;
    }
    close(p[0]);
    ok(0, label);
    return pid;
}

static void t_stress(unsigned rounds)
{
    struct maux_kstat_sys base, ks;
    struct maux_kstat_mask bm, mm;
    int fd[4], have_kstat, have_mask, status;
    unsigned i, j;
    pid_t pid;

    /* Warm the spawn cache once so the baseline includes its retained bank. */
    pid = spawn_holder("hold", -1, "stress warmup ready");
    if (pid > 0) {
        ok(kill(pid, SIGKILL) == 0, "stress warmup kill");
        ok(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
           WTERMSIG(status) == SIGKILL, "stress warmup reaped");
    }
    four_free("sockets free after stress warmup");
    have_kstat = maux_kstat_sys(&base) == 0;
    have_mask = maux_kstat_mask(&bm) == 0;
    ok(have_kstat, "kstat baseline");

    for (i = 0; i < rounds; ++i) {
        /* connect/disconnect all four chip sockets in this process */
        for (j = 0; j < 4; ++j)
            fd[j] = connected(7);
        ok(fd[0] >= 3 && fd[1] >= 3 && fd[2] >= 3 && fd[3] >= 3,
           "stress connect four");
        for (j = 0; j < 4; ++j)
            if (fd[j] >= 3)
                close(fd[j]);
        four_free("sockets free after connect/disconnect");

        /* a child holding all four sockets, killed while the parent has NOT
         * reaped it yet: the sockets and OFT/pipe slots are free at once. */
        pid = spawn_holder("hold", -1, "stress hold ready");
        if (pid > 0) {
            if (i & 1)
                sleep(1);
            ok(kill(pid, SIGKILL) == 0, "stress kill holder");
            four_free("sockets free after killed holder");
            if (have_kstat) {
                ok(maux_kstat_sys(&ks) == 0, "kstat after cycle");
                ok(ks.oft_used == base.oft_used, "OFT baseline");
                ok(ks.pipes_used == base.pipes_used, "pipe baseline");
            }
            ok(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
               WTERMSIG(status) == SIGKILL, "stress holder reaped");
        }

        /* the child inherits a copy of a connected socket and is killed:
         * its OFT reference goes, the parent's socket must keep working */
        fd[0] = connected(7);
        ok(fd[0] >= 3, "stress parent socket");
        if (fd[0] >= 3) {
            pid = spawn_holder("wait", fd[0], "stress wait ready");
            if (pid > 0) {
                ok(kill(pid, SIGKILL) == 0, "stress kill waiter");
                ok(ksock_status(fd[0]) & KSOCK_CONN,
                   "parent socket survives child kill");
                ok(write(fd[0], "z", 1) == 1 && read(fd[0], buf, 1) == 1 &&
                   buf[0] == 'z', "parent socket still works");
                ok(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
                   WTERMSIG(status) == SIGKILL, "stress waiter reaped");
            }
            close(fd[0]);
        }
        four_free("sockets free after inherited copy");

        for (j = 3; j < 8; ++j) {
            errno = 0;
            ok(fcntl((int)j, F_GETFL) == -1 && errno == EBADF,
               "descriptor baseline");
        }
        if (have_kstat) {
            ok(maux_kstat_sys(&ks) == 0, "kstat after cycle");
            ok(ks.oft_used == base.oft_used, "OFT baseline");
            ok(ks.pipes_used == base.pipes_used, "pipe baseline");
            ok(ks.banks_free == base.banks_free, "free bank baseline");
            ok(ks.banks_lazy == base.banks_lazy, "lazy bank baseline");
        }
        if (have_mask)
            ok(maux_kstat_mask(&mm) == 0 && mm.count == bm.count,
               "live process baseline");
    }
}

static void bulk_irq_test(void)
{
    /* Divisor zero, 8N1. The simulator injects one byte already in flight
     * into each SmartPort↔VFS and W5100↔user transfer direction. */
    unsigned char parm[6] = {0, 0x10, 16};
    unsigned n, seen = 0;
    int fd, ser;

    if (maux_syscall_a(28, parm) & 0x100)
        exit(1);
    ser = open("/dev/ttya0", O_RDONLY | O_NONBLOCK);
    if (ser < 0)
        exit(1);
    MARK(3);
    for (n = 0; n < 512; ++n)
        buf[n] = pattern(n);
    /* Minix path on purpose (A2-1044): this phase exercises the
     * SmartPort bulk windows; /tmp is Bank 58 tmpfs on the workstation
     * card and never opens a Bank 59 disk window. tmpfs file I/O is
     * covered by the workstation tmpfs fixture. */
    fd = open("/root/bi", O_CREAT | O_TRUNC | O_RDWR, 0600);
    if (fd < 0)
        exit(1);
    ok(write(fd, buf, 512) == 512, "disk write");
    close(fd);
    fd = open("/root/bi", O_RDONLY);
    if (fd < 0)
        exit(1);
    ok(read(fd, buf + 512, 512) == 512 && !memcmp(buf, buf + 512, 512), "disk read");
    close(fd);

    fd = connected(7);
    if (fd < 0)
        exit(1);
    ok(write_all(fd, buf, 512) == 0, "chip write");
    for (n = 0; n < 512;) {
        int k = read(fd, buf + 512 + n, 512 - n);
        if (k <= 0)
            break;
        n += (unsigned)k;
    }
    ok(n == 512 && !memcmp(buf, buf + 512, 512), "chip read");
    close(fd);

    ok(read(ser, buf, 6) == 6, "six SSC bytes");
    for (n = 0; n < 6; ++n)
        if (buf[n] >= 0xA0 && buf[n] <= 0xA5)
            seen |= 1u << (buf[n] - 0xA0);
    ok(seen == 63, "one SSC byte per transfer direction");
    close(ser);
}

int main(int argc, char **argv)
{
    unsigned n = argc > 2 ? (unsigned)atoi(argv[2]) : 4096;
    const char *what = argc > 1 ? argv[1] : "test";
    if (!strcmp(what, "test")) {
        t_echo();
        t_source(n);
        t_child_source(n);
        t_failures();
        t_send();
        t_udp();
        t_limits();
    } else if (!strcmp(what, "bulkirq")) {
        bulk_irq_test();
    } else if (!strcmp(what, "wedge")) {
        t_wedge();
    } else if (!strcmp(what, "server")) {
        t_listen();
        t_listeners();
        t_80store();
    } else if (!strcmp(what, "mark")) {
        MARK(n);
        return 0;
    } else if (!strcmp(what, "free")) {
        four_free("sockets free");
    } else if (!strcmp(what, "stress")) {
        t_stress(n ? n : 4);
    } else if (!strcmp(what, "hold")) {
        int i;
        for (i = 0; i < 4; ++i)
            if (connected(7) < 0)
                return 1;
        maux_set_binary(1, 1);
        write(1, "R", 1);
        for (;;)
            sleep(10);
    } else if (!strcmp(what, "wait")) {
        maux_set_binary(1, 1);
        write(1, "R", 1);
        for (;;)
            sleep(10);
    } else if (!strcmp(what, "kill") && argc > 2) {
        int status = 0, p[2] = {-1, -1};
        unsigned char acts[4];
        /* A2-3085: maux has no exec; execv() spawns a grandchild, waits for it
         * and exits, so a SIGKILL of a fork+execv child killed only the waiting
         * stub and left the program adopted by init holding its socket.  Spawn
         * the command directly and kill its real pid.  A2-3473: wait for its
         * first stdout line instead of a fixed 3 s, and require four free
         * sockets BEFORE the parent reaps the killed server. */
        if (pipe(p) == 0) {
            acts[0] = MAUX_FDACT_DUP;
            acts[1] = 1;
            acts[2] = (unsigned char)p[1];
            acts[3] = MAUX_FDACT_END;
        }
        {
            pid_t pid = maux_spawn(argv[2], argv + 2, p[0] >= 0 ? acts : 0, 0);
            if (p[1] >= 0)
                close(p[1]);
            ok(pid > 0, "spawn");
            if (pid > 0) {
                if (p[0] >= 0) {
                    int n = 0;
                    unsigned char *q;
                    while (n < 512 && (wait_for(p[0], POLLIN, 15000) & POLLIN)) {
                        int k = read(p[0], buf + n, 64);
                        if (k <= 0)
                            break;
                        write(1, buf + n, (unsigned)k);
                        n += k;
                        for (q = buf + n - k; q < buf + n; ++q)
                            if (*q == '\n' || *q == '\r') {
                                n = 512;
                                break;
                            }
                    }
                    close(p[0]);
                } else {
                    sleep(3);
                }
                ok(kill(pid, SIGKILL) == 0, "kill");
                four_free("sockets free after the kill");
                ok(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
                   WTERMSIG(status) == SIGKILL, "killed");
            } else if (p[0] >= 0) {
                close(p[0]);
            }
        }
    } else if (!strcmp(what, "nodev")) {
        ok(tcp(7) == -1 && errno == ENODEV, "no chip");
        ok(ksock_listen(80) == -1 && errno == ENODEV, "no chip, no listener");
    } else if (!strcmp(what, "nosys")) {
        ok(tcp(7) == -1 && errno == ENOSYS, "cogs open");
        ok(ksock_listen(80) == -1 && errno == ENOSYS, "cogs listen");
    } else if (!strcmp(what, "rx") || !strcmp(what, "brx")) {
        rx(n, what[0] == 'b');
    } else if (!strcmp(what, "tx") || !strcmp(what, "btx")) {
        tx(n, what[0] == 'b');
    } else {
        return 2;
    }
    printf("KSOCKT %u/%u\n", checks - bad, checks);
    return bad != 0;
}

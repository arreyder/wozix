/* nbtest -- A2-961: poll() and O_NONBLOCK on the direct-boot kernel.
 *
 *   nbtest                            pipes, /dev/null, the console, /dev/ttya0
 *   nbtest net ECHO LISTEN UDP        connections through the gateway (scripts/check-direct-poll.py
 *                                     runs the far end on those 127.0.0.1 ports)
 *
 * Prints "FAIL ..." for what fails, then "NBTEST passed/total". */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>

static unsigned total, failed;
static char buf[320];

static void check(int ok, const char *what)
{
    ++total;
    if (!ok) {
        ++failed;
        printf("FAIL %s e=%d\n", what, errno);
    }
}

static unsigned long now(void)
{
    struct maux_tickinfo t;
    maux_tick(&t);
    return t.ticks;
}

static unsigned long syscalls(void)
{
    static struct maux_kstat_sys k;
    maux_kstat_sys(&k);
    return k.syscalls;
}

/* one descriptor: what poll() returns, and *GOT its revents */
static int poll1(int fd, int events, int timeout, short *got)
{
    struct pollfd f;
    int r;
    f.fd = fd;
    f.events = (short)events;
    f.revents = 0x7FFF;
    r = poll(&f, 1, timeout);
    *got = f.revents;
    return r;
}

static void nonblock(int fd, int on)
{
    check(fcntl(fd, F_SETFL, on ? O_NONBLOCK : 0) == 0, "F_SETFL");
    check(((fcntl(fd, F_GETFL) & O_NONBLOCK) != 0) == on, "F_GETFL");
}

static int would_block(int r)
{
    return r == -1 && errno == EAGAIN;
}

/* A child that waits TICKS, then writes N bytes to (or reads them from) FD, and stays a while:
 * the sleeper must be woken by that transfer. UNUSED, the pipe's other end, is closed first,
 * and the child's exit comes late, so that neither close wakes the sleeper by another road. */
static int helper(int fd, int unused, unsigned ticks, unsigned n, int reads)
{
    int pid = fork();
    if (pid)
        return pid;
    close(unused);
    maux_poll(0, now() + ticks);
    if (reads)
        read(fd, buf, n);
    else
        write(fd, buf, n);
    maux_poll(0, now() + 180);
    _exit(0);
    return 0;
}

static void reap(void)
{
    unsigned char st;
    maux_wait(&st);
}

static void pipes(void)
{
    static char big[300];
    int p[2], q[2], d, n, r;
    short got;
    unsigned long t, s;
    struct pollfd two[2];

    check(pipe(p) == 0, "pipe");
    nonblock(p[0], 1);
    errno = 0;
    check(would_block(read(p[0], buf, 4)), "empty read is EAGAIN");
    check(poll1(p[0], POLLIN, 0, &got) == 0 && !got, "empty pipe: poll 0");
    t = now();
    check(poll1(p[0], POLLIN, 200, &got) == 0, "empty pipe: poll times out");
    t = now() - t;
    check(t >= 12 && t < 60, "200 ms is about 12 ticks");
    check(poll1(p[1], POLLOUT, 0, &got) == 1 && got == POLLOUT, "empty pipe writable");

    check(write(p[1], "hello", 5) == 5, "write");
    check(poll1(p[0], POLLIN | POLLOUT, 1000, &got) == 1 && got == POLLIN, "data: POLLIN");
    check(read(p[0], buf, 8) == 5 && !memcmp(buf, "hello", 5), "data read");

    /* full: 255 bytes, PIPE_BUF 128 */
    nonblock(p[1], 1);
    for (n = 0; (r = write(p[1], big, 64)) == 64; n += 64)
        ;
    check(would_block(r) && n == 192, "an atomic write with no room is EAGAIN");
    check(poll1(p[1], POLLOUT, 0, &got) == 0 && !got, "under PIPE_BUF of room: not writable");
    check(write(p[1], big, 63) == 63, "what fits, fits");
    check(would_block(write(p[1], big, 1)), "full pipe: EAGAIN");
    check(read(p[0], buf, 200) == 200, "drain 200");
    check(poll1(p[1], POLLOUT, 0, &got) == 1 && got == POLLOUT, "drained: writable");
    check(write(p[1], big, 300) == 200, "a long write takes the room there is");
    for (n = 0; (r = read(p[0], buf, sizeof buf)) > 0; n += r)
        ;
    check(would_block(r) && n == 255, "read all, then EAGAIN");

    /* the flag goes with dup */
    d = dup(p[0]);
    check(d >= 0 && (fcntl(d, F_GETFL) & O_NONBLOCK) && would_block(read(d, buf, 1)), "dup keeps O_NONBLOCK");
    close(d);

    /* writer gone */
    write(p[1], "ab", 2);
    close(p[1]);
    check(poll1(p[0], POLLIN, 0, &got) == 1 && got == (POLLIN | POLLHUP), "writer closed, data: IN|HUP");
    check(read(p[0], buf, 4) == 2, "the data is still there");
    check(poll1(p[0], POLLIN, -1, &got) == 1 && got == (POLLIN | POLLHUP), "writer closed, empty: IN|HUP");
    check(read(p[0], buf, 4) == 0, "end of file, not EAGAIN");
    check(poll1(p[0], 0, 0, &got) == 1 && got == POLLHUP, "HUP unasked");
    close(p[0]);

    check(pipe(q) == 0, "pipe 2");
    close(q[0]);
    check(poll1(q[1], POLLOUT, 0, &got) == 1 && got == POLLERR, "reader closed: POLLERR");
    close(q[1]);
    check(poll1(q[1], POLLIN, 0, &got) == 1 && got == POLLNVAL, "closed descriptor: POLLNVAL");

    /* two pipes, one of them written later: the sleeper wakes, without spinning */
    check(pipe(p) == 0 && pipe(q) == 0, "two pipes");
    helper(q[1], q[0], 30, 1, 0);
    two[0].fd = p[0];
    two[0].events = POLLIN;
    two[1].fd = q[0];
    two[1].events = POLLIN;
    s = syscalls();
    t = now();
    r = poll(two, 2, -1);
    check(r == 1 && !two[0].revents && (two[1].revents & POLLIN), "multiplex: the written one");
    t = now() - t;
    check(t >= 20 && t < 120, "it slept until then, and no longer");
    check(syscalls() - s < 20, "no busy loop (reader)");
    reap();
    close(p[0]);
    close(p[1]);
    close(q[0]);
    close(q[1]);

    /* a blocking read still blocks */
    check(pipe(p) == 0, "pipe 3");
    helper(p[1], p[0], 20, 1, 0);
    t = now();
    check(read(p[0], buf, 1) == 1 && now() - t >= 10, "blocking read waits");
    reap();

    /* waiting to write: woken when the reader drains */
    nonblock(p[1], 1);
    while (write(p[1], big, 64) == 64)
        ;
    helper(p[0], p[1], 20, 192, 1);
    s = syscalls();
    t = now();
    check(poll1(p[1], POLLOUT, 5000, &got) == 1 && got == POLLOUT, "full pipe: woken by the reader");
    t = now() - t;
    check(t >= 10 && t < 120, "when it read, not later");
    check(syscalls() - s < 20, "no busy loop (writer)");
    reap();
    close(p[0]);
    close(p[1]);
}

static void devices(void)
{
    short got;
    int fd, n, have;

    fd = open("/dev/null", O_RDWR);
    check(fd >= 0 && poll1(fd, POLLIN | POLLOUT, -1, &got) == 1 && got == (POLLIN | POLLOUT), "/dev/null ready");
    close(fd);

    nonblock(0, 1);
    check(would_block(read(0, buf, 8)), "console: EAGAIN with nothing typed");
    check(poll1(0, POLLIN, 0, &got) == 0 && !got, "console: not readable");
    check(poll1(1, POLLOUT, 0, &got) == 1 && got == POLLOUT, "console: writable");
    puts("TYPE>");
    check(poll1(0, POLLIN, 30000, &got) == 1 && got == POLLIN, "console: a line arrives");
    n = read(0, buf, 16);
    check(n == 4 && !memcmp(buf, "abc\n", 4), "console: the line");
    nonblock(0, 0);

    fd = open("/dev/ttya0", O_RDONLY);
    check(fd >= 0, "open ttya0");
    nonblock(fd, 1);
    check(would_block(read(fd, buf, 8)), "ttya0: EAGAIN with nothing received");
    check(poll1(fd, POLLIN, 100, &got) == 0, "ttya0: poll times out");
    puts("SER?");
    check(poll1(fd, POLLIN, 30000, &got) == 1 && got == POLLIN, "ttya0: bytes arrive");
    for (have = 0; have < 3;) {
        n = read(fd, buf + have, 8);
        if (n > 0)
            have += n;
        else if (!would_block(n) || poll1(fd, POLLIN, 5000, &got) != 1)
            break;
    }
    check(have == 3 && !memcmp(buf, "xyz", 3), "ttya0: the bytes");
    close(fd);
}

/* a line for the far end, on connection ID */
static void say(int id, const char *line)
{
    net_set_conn((unsigned)id);
    net_write(line, (unsigned)strlen(line));
}

static void sockets(const char *echo, unsigned lport, const char *udp)
{
    struct pollfd three[3];
    unsigned actual;
    int id, lid, c, p[2], n, have;
    short got;
    unsigned long t, s;

    snprintf(buf, sizeof buf, "tcp://127.0.0.1:%s", echo);
    check(net_open(buf) == 0, "net_open");
    id = (int)net_get_conn();
    nonblock(NET_FD(id), 1);
    check(would_block(net_read(buf, 16)), "socket: EAGAIN with nothing sent");
    check(poll1(NET_FD(id), POLLIN, 0, &got) == 0 && !got, "socket: not readable");
    check(poll1(NET_FD(id), POLLOUT, 5000, &got) == 1 && got == POLLOUT, "socket: writable");
    say(id, "ping\n");
    check(poll1(NET_FD(id), POLLIN, 20000, &got) == 1 && got == POLLIN, "socket: the echo arrives");
    for (have = 0; have < 5 && (n = net_read(buf + have, 16)) > 0;)
        have += n;
    check(have == 5 && !memcmp(buf, "ping\n", 5), "socket: the echo");
    t = now();
    check(poll1(NET_FD(id), POLLIN, 500, &got) == 0, "socket: poll times out");
    check(now() - t >= 30, "after half a second");

    lid = net_listen(lport, &actual);
    check(lid > 0 && actual == lport, "net_listen");
    nonblock(NET_FD(lid), 1);
    check(would_block(net_accept((unsigned)lid)), "accept: EAGAIN with nobody there");
    check(poll1(NET_FD(lid), POLLIN, 0, &got) == 0, "listener: not ready");
    say(id, "connect\n");
    check(poll1(NET_FD(lid), POLLIN, 30000, &got) == 1 && got == POLLIN, "listener: a connection");
    c = net_accept((unsigned)lid);
    check(c > 0, "accept");
    nonblock(NET_FD(c), 1);

    /* a pipe and two connections */
    check(pipe(p) == 0, "pipe for the set");
    three[0].fd = NET_FD(id);
    three[1].fd = NET_FD(c);
    three[2].fd = p[0];
    three[0].events = three[1].events = three[2].events = POLLIN;
    check(poll(three, 3, 0) == 0, "set: nothing yet");
    say(id, "say\n");
    s = syscalls();
    n = poll(three, 3, 20000);
    check(n == 1 && three[1].revents == POLLIN && !three[0].revents && !three[2].revents, "set: the accepted one");
    (void)s;
    net_set_conn((unsigned)c);
    for (have = 0; have < 3 && (n = net_read(buf + have, 16)) > 0;)
        have += n;
    check(have == 3 && !memcmp(buf, "hi\n", 3), "accepted: the data");
    write(p[1], "z", 1);
    check(poll(three, 3, -1) == 1 && three[2].revents == POLLIN, "set: now the pipe");
    read(p[0], buf, 1);
    close(p[0]);
    close(p[1]);

    say(id, "bye\n");
    check(poll1(NET_FD(c), POLLIN, 20000, &got) == 1 && (got & POLLHUP), "peer closed: POLLHUP");
    net_set_conn((unsigned)c);
    check(net_read(buf, 16) == 0, "peer closed: end of file");
    check(net_close() == 0, "close accepted");
    check(net_listen_close((unsigned)lid) == 0, "close listener");
    net_set_conn((unsigned)id);
    check(net_close() == 0, "close");
    check(poll1(NET_FD(id), POLLIN, 0, &got) == 1 && (got & (POLLNVAL | POLLERR)), "a closed connection");

    snprintf(buf, sizeof buf, "127.0.0.1:%s", udp);
    check(net_send_udp(buf, "dgram", 5) == 0, "udp send");
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "net"))
        sockets(argv[2], (unsigned)atoi(argv[3]), argv[4]);
    else {
        pipes();
        devices();
    }
    printf("NBTEST %u/%u END\n", total - failed, total);    /* the harness waits for END */
    return failed != 0;
}

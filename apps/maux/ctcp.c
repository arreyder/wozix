/* Native lifecycle checks and scheduler probe, run by a2test in MAME. */
#include <errno.h>
#include <net.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t caught;
static unsigned failures;
static unsigned char data[192];
static volatile unsigned char *const mailbox = (volatile unsigned char *)0x0300;
static volatile unsigned char *const mark = (volatile unsigned char *)0x037c;

static void publish(unsigned char state)
{
    /* maux stores argv strings at $0300. Publish only after using them. */
    mailbox[0] = 'A'; mailbox[1] = '2'; mailbox[2] = 'L'; mailbox[3] = 'B';
    mailbox[5] = (unsigned char)failures;
    mailbox[6] = 0;
#ifdef __CC65__
    mailbox[7] = 2;
#else
    mailbox[7] = 3;
#endif
    mailbox[8] = 'C'; mailbox[9] = 'T'; mailbox[10] = 'C'; mailbox[11] = 'P'; mailbox[12] = 0;
    mailbox[4] = state;
}

static int check(int ok, const char *name)
{
    if (!ok) {
        ++failures;
        fprintf(stderr, "FAIL %s errno=%d status=%u\n", name, errno, net_error());
    }
    return ok;
}

static int connect_port(const char *port)
{
    char url[28];
    if (strlen(port) > 5) {
        errno = EINVAL;
        return -1;
    }
    sprintf(url, "tcp://127.0.0.1:%s", port);
    return net_open(url);
}

static void on_int(int sig)
{
    caught = (unsigned char)sig;
}

static void interrupt_test(const char *port, int transmit)
{
    pid_t parent = getpid(), p;
    unsigned long before;
    int r, saved;
    if (!check(connect_port(port) == 0, "interrupt connect"))
        return;
    caught = 0;
    p = fork();
    if (p == 0) {
        usleep(transmit ? 16667UL : 400000UL);
        _exit(kill(parent, SIGINT) != 0);
    }
    if (!check(p > 0, "fork interrupter")) {
        net_cancel();
        return;
    }
    before = net_frames();
    r = transmit ? net_write(data, sizeof data) : net_read(data, 1);
    saved = errno;
    waitpid(p, 0, 0);
    errno = saved;
    check(r < 0 && errno == EINTR && caught == SIGINT && net_frames() > before,
          transmit ? "interrupt transmit" : "interrupt receive");
    net_cancel();
}

static void abandoned(const char *port)
{
    int fds[2], ready;
    pid_t p;
    if (!check(pipe(fds) == 0, "ready pipe"))
        return;
    p = fork();
    if (p == 0) {
        close(fds[0]);
        if (connect_port(port) == 0)
            write(fds[1], "!", 1);
        close(fds[1]);
        sleep(60);
        _exit(1);
    }
    close(fds[1]);
    if (check(p > 0, "fork abandoned")) {
        ready = read(fds[0], data, 1);
        check(ready == 1, "abandoned connected");
        check(kill(p, SIGKILL) == 0, "process termination");
        check(waitpid(p, 0, 0) == p, "reap terminated process");
    }
    close(fds[0]);
}

static void lifecycle(char **argv)
{
    static const unsigned char prefix[5] = {0, 0x7E, 0xFF, 0x16, 0x13};
    int n, total;
    check(signal(SIGINT, on_int) != SIG_ERR, "catch SIGINT");
    check(connect_port(argv[4]) < 0 && errno == ECONNREFUSED && net_error() == 200, "refused");
    if (check(connect_port(argv[2]) == 0, "timeout connect")) {
        net_set_timeout(90);
        check(net_read(data, 1) < 0 && errno == ETIMEDOUT && net_error() == 138, "receive timeout");
        net_set_timeout(0);
    }
    interrupt_test(argv[2], 0);
    interrupt_test(argv[2], 1);
    if (check(connect_port(argv[3]) == 0, "reset connect")) {
        check(net_write("!", 1) == 1, "reset trigger");
        total = 0;
        while (total < sizeof prefix && (n = net_read(data + total, sizeof prefix - total)) > 0)
            total += n;
        check(total == sizeof prefix && !memcmp(data, prefix, sizeof prefix), "prefix before reset");
        check(net_read(data, 1) < 0 && errno == ECONNRESET && net_error() == 204, "remote reset");
        net_close();
    }
    abandoned(argv[2]);
    if (check(connect_port(argv[2]) == 0, "connection after process termination"))
        check(net_close() == 0, "close after process termination");
    printf("TCP LIFECYCLE %s\n", failures ? "FAIL" : "PASS");
}

static void restart(char **argv)
{
    if (check(connect_port(argv[2]) == 0, "pre-restart connect")) {
        check(net_write("!", 1) == 1, "restart trigger");
        check(net_read(data, 1) < 0 && (errno == ETIMEDOUT || errno == ECONNRESET), "outstanding read fails");
        net_cancel();
    }
    sleep(6);
    if (check(connect_port(argv[3]) == 0, "post-restart connect")) {
        check(net_write("R", 1) == 1 && net_shutdown_write() == 0, "post-restart write and FIN");
        check(net_read(data, 1) == 1 && data[0] == 'R' && net_read(data, 1) == 0, "post-restart echo and EOF");
        net_close();
    }
    printf("TCP RESTART %s\n", failures ? "FAIL" : "PASS");
}

#define CLIENTS 8

static void scale(const char *port)
{
    int fds[2], status, i, opened = 0;
    pid_t clients[CLIENTS];
    if (!check(pipe(fds) == 0, "scale pipe"))
        return;
    for (i = 0; i < CLIENTS; ++i) {
        clients[i] = fork();
        if (clients[i] == 0) {
            int connected = connect_port(port) == 0;
            close(fds[0]);
            write(fds[1], connected ? "1" : "0", 1);
            close(fds[1]);
            if (!connected || net_write("X", 1) != 1 || net_shutdown_write() < 0
                || net_read(data, 1) != 1 || data[0] != 'X' || net_read(data, 1) != 0)
                _exit(1);
            _exit(net_close() != 0);
        }
        if (!check(clients[i] > 0, "fork scale client"))
            break;
        ++opened;
    }
    close(fds[1]);
    for (i = 0; i < opened; ++i)
        check(read(fds[0], data, 1) == 1 && data[0] == '1', "scale client ready");
    close(fds[0]);
    check(opened == CLIENTS && connect_port(port) < 0 && net_error() == 255, "ninth connection refused");
    for (i = 0; i < opened; ++i)
        check(waitpid(clients[i], &status, 0) == clients[i] && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "scale client echo and EOF");
    if (check(connect_port(port) == 0, "capacity returns after close")) {
        check(net_write("Y", 1) == 1 && net_shutdown_write() == 0, "capacity recovery write");
        check(net_read(data, 1) == 1 && data[0] == 'Y' && net_read(data, 1) == 0, "capacity recovery echo");
        check(net_close() == 0, "capacity recovery close");
    }
    printf("TCP SCALE %s\n", failures ? "FAIL" : "PASS");
}

static void tick_probe(void)
{
    unsigned i, before, now, gap, max_gap = 0;
    unsigned long total = 0;
    before = (unsigned)clock();
    for (i = 0; i < 300; ++i) {
        *mark = 205;
        if (!check(usleep(16000UL) == 0, "scheduler sleep"))
            break;
        *mark = 206;
        now = (unsigned)clock();
        gap = now - before;
        total += gap;
        if (gap > max_gap)
            max_gap = gap;
        before = now;
    }
    printf("ticks %u %lu %u\n", i, total, max_gap);
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "life"))
        lifecycle(argv);
    else if (argc == 4 && !strcmp(argv[1], "restart"))
        restart(argv);
    else if (argc == 3 && !strcmp(argv[1], "scale"))
        scale(argv[2]);
    else if (argc == 2 && !strcmp(argv[1], "ticks"))
        tick_probe();
    else
        check(0, "arguments");
    publish(2);
    return failures != 0;
}

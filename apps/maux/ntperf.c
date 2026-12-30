/* Reproducible native TCP and scheduler workloads for a2test netbench. */
#include <bankmem.h>
#include <fcntl.h>
#include <maux.h>
#include <net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { UPLOAD, DOWNLOAD, DUPLEX, PING };
enum { MAX_CLIENTS = 8, CHUNK = 128, SAMPLES = 300 };

static unsigned char tx[CHUNK], rx[CHUNK];
static unsigned char diskbuf[1024];
static unsigned gaps[SAMPLES];
static volatile unsigned char *const mark = (volatile unsigned char *)0x037c;
static volatile unsigned char *const mailbox = (volatile unsigned char *)0x0300;
static pid_t start_load(char mode);

static unsigned char pattern(unsigned n)
{
    return (unsigned char)(n * 73u + (n >> 8) * 17u + 19u);
}

static int stream(const char *port, unsigned length, int mode, unsigned index)
{
    unsigned sent = 0, got = 0, irqs, over, drops, count, i;
    unsigned want_sent = mode == DOWNLOAD ? 0 : length;
    unsigned want_got = mode == UPLOAD ? 0 : length;
    unsigned long begin = clock(), frames = net_frames();
    int flags, n, fin = 0, eof = 0, progress;
    char url[28], line[96];
    sprintf(url, "tcp://127.0.0.1:%s", port);
    if (net_open(url) < 0)
        goto fail;
    if (mode == PING) {
        for (; sent < length; ++sent) {
            tx[0] = pattern(sent);
            *mark = 203;
            if (net_write(tx, 1) != 1 || net_read(rx, 1) != 1 || rx[0] != tx[0])
                goto fail;
            *mark = 204;
            ++got;
        }
    }
    for (;;) {
        flags = net_poll();
        if (flags < 0 || (flags & (NET_POLL_ERR | NET_POLL_NVAL)))
            goto fail;
        progress = 0;
        if (!eof && (flags & NET_POLL_IN)) {
            n = net_read(rx, sizeof rx);
            if (n < 0 || got + n > want_got)
                goto fail;
            for (i = 0; i < (unsigned)n; ++i) {
                if (rx[i] != pattern(got++))
                    goto fail;
            }
            eof = n == 0;
            progress = 1;
        }
        if (sent == want_sent) {
            if (!fin) {
                if (net_shutdown_write() < 0)
                    goto fail;
                fin = progress = 1;
            }
        } else if (flags & NET_POLL_OUT) {
            count = want_sent - sent;
            if (count > sizeof tx)
                count = sizeof tx;
            for (i = 0; i < count; ++i)
                tx[i] = pattern(sent + i);
            n = net_write(tx, count);
            if (n < 0)
                goto fail;
            sent += n;
            progress |= n != 0;
        }
        if (fin && eof && (flags & NET_POLL_FIN))
            break;
        if (!progress && usleep(16000UL) < 0)
            goto fail;
    }
    if (got != want_got || net_close() < 0 || net_serial_stats(&irqs, &over, &drops) < 0)
        goto fail;
    n = sprintf(line, "stream %u %u %u %lu %lu %u %u %u\n",
                index, sent, got, clock() - begin, net_frames() - frames, irqs, over, drops);
    return write(1, line, n) != n;

fail:
    n = sprintf(line, "stream %u failed after %u/%u status %u\n", index, sent, got, net_error());
    write(1, line, n);
    net_cancel();
    return 1;
}

static int run(int argc, char **argv)
{
    unsigned length = atoi(argv[3]), clients = atoi(argv[4]), i, started = 0;
    unsigned window = atoi(argv[5]), rounds = atoi(argv[6]), j, loads = 0;
    pid_t pids[MAX_CLIENTS], loadpid[2];
    struct bm_stat before, after;
    int mode = atoi(argv[1]), status, bad = 0;
    if (mode < UPLOAD || mode > PING || !length || !clients || clients > MAX_CLIENTS ||
        strlen(argv[2]) > 5 || (mode == PING && clients != 1) ||
        !window || window > 8 || !rounds || rounds > 32 || net_set_reply_window(window) < 0 ||
        bm_stat(&before) < 0)
        return 1;
    if (argc == 8) {
        for (i = 0; argv[7][i] && i < 2; ++i) {
            loadpid[i] = start_load(argv[7][i]);
            if (loadpid[i] < 0) {
                bad = 1;
                break;
            }
            ++loads;
        }
    }
    *mark = 201;
    *mark = 0;  /* A fork copies the page, including the mark byte. */
    if (clients == 1) {
        for (j = 0; j < rounds; ++j)
            if (stream(argv[2], length, mode, j)) {
                bad = 1;
                break;
            }
    } else {
        for (i = 0; i < clients; ++i) {
            pids[i] = fork();
            if (pids[i] == 0) {
                for (j = 0; j < rounds; ++j)
                    if (stream(argv[2], length, mode, i * rounds + j))
                        _exit(1);
                _exit(0);
            }
            if (pids[i] < 0)
                break;
            ++started;
        }
        bad |= started != clients;
        for (i = 0; i < started; ++i) {
            if (waitpid(pids[i], &status, 0) != pids[i] || !WIFEXITED(status) || WEXITSTATUS(status))
                bad = 1;
        }
    }
    *mark = 202;
    for (i = 0; i < loads; ++i)
        if (waitpid(loadpid[i], &status, 0) != loadpid[i] || !WIFEXITED(status) || WEXITSTATUS(status))
            bad = 1;
    if (bm_stat(&after) < 0 || before.free != after.free || before.mine != after.mine)
        bad = 1;
    if (!bad)
        printf("done %u %u\n", before.free, after.free);
    return bad;
}

static int probe(unsigned delay)
{
    unsigned i, before, now;
    if (delay && sleep(delay))
        return 1;
    before = (unsigned)clock();
    for (i = 0; i < SAMPLES; ++i) {
        *mark = 205;
        if (usleep(16000UL) < 0)
            return 1;
        *mark = 206;
        now = (unsigned)clock();
        gaps[i] = now - before;
        before = now;
    }
    for (i = 0; i < SAMPLES; ++i)
        printf("%u\n", gaps[i]);
    return 0;
}

static int load(char mode, unsigned units)
{
    int fd = -1, n;
    unsigned i;
    unsigned long begin = clock();
    volatile unsigned value = 1;
    if (mode == 'r')
        fd = open("/tmp/perfin", O_RDONLY);
    else if (mode == 'w') {
        memset(diskbuf, 'X', sizeof diskbuf);
        fd = open("/tmp/perfout", O_WRONLY | O_CREAT | O_EXCL, 0666);
    }
    if (mode != 'c' && fd < 0)
        return 1;
    *mark = mode == 'c' ? 209 : 207;
    while (units--) {
        if (mode == 'c') {
            for (i = 0; i != 1024; ++i)
                value = value * 5u + i;
        } else {
            n = mode == 'r' ? read(fd, diskbuf, sizeof diskbuf) : write(fd, diskbuf, sizeof diskbuf);
            if (n != sizeof diskbuf || diskbuf[0] != 'X' || diskbuf[sizeof diskbuf - 1] != 'X') {
                close(fd);
                return 1;
            }
        }
    }
    if (fd >= 0 && close(fd) < 0)
        return 1;
    *mark = mode == 'c' ? 210 : 208;
    printf("load %c %lu %u\n", mode, clock() - begin, value);
    return 0;
}

static pid_t start_load(char mode)
{
    pid_t p = fork();
    int fd, status;
    if (p != 0)
        return p;
    if (mode == 'b' || mode == 't') {
        char *av[4];
        av[0] = "lbsort";
        av[1] = mode == 'b' ? "-v" : "-Tv";
        av[2] = "/tmp/w1";
        av[3] = 0;
        fd = open("/tmp/w1s", O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd < 0 || dup2(fd, 1) < 0 || close(fd) < 0)
            _exit(1);
        *mark = 207;
        *mark = 0;
        p = maux_spawn("/bin/lbsort", av, 0, 0);
        if (p < 0 || waitpid(p, &status, 0) != p || !WIFEXITED(status) || WEXITSTATUS(status))
            _exit(1);
        *mark = 208;
        _exit(0);
    }
    fd = open("/tmp/load", O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0 || dup2(fd, 1) < 0 || close(fd) < 0)
        _exit(1);
    exit(load(mode, mode == 'c' ? 120 : 128));
}

int main(int argc, char **argv)
{
    int bad = 1;
    if (argc == 7 || argc == 8)
        bad = run(argc, argv);
    else if ((argc == 2 || argc == 3) && !strcmp(argv[1], "probe"))
        bad = probe(argc == 3 ? atoi(argv[2]) : 0);
    memcpy((void *)mailbox, "A2LB", 4);
    mailbox[5] = bad;
    mailbox[6] = 0;
#ifdef __CC65__
    mailbox[7] = 2;
#else
    mailbox[7] = 3;
#endif
    memcpy((void *)(mailbox + 8), "NTPERF", 7);
    mailbox[4] = 2;
    return bad;
}

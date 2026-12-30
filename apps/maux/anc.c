/* anc: copy a file into a TCP connection and save the remote byte stream. */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <net.h>

#define CHUNK 128

static unsigned char input[CHUNK], output[CHUNK];
static unsigned long sent, received;
static volatile sig_atomic_t interrupted;
static volatile unsigned char *const mailbox = (volatile unsigned char *)0x0300;

static void on_signal(int sig)
{
    interrupted = (sig_atomic_t)sig;
}

static void result(unsigned char state, unsigned char failed)
{
    /* maux stores argv strings at $0300. Publish only after using them. */
    mailbox[0] = 'A'; mailbox[1] = '2'; mailbox[2] = 'L'; mailbox[3] = 'B';
    mailbox[5] = failed;
    mailbox[6] = 0;
#ifdef __CC65__
    mailbox[7] = 2;
#else
    mailbox[7] = 3;
#endif
    mailbox[8] = 'A'; mailbox[9] = 'N'; mailbox[10] = 'C'; mailbox[11] = 0;
    mailbox[4] = state;
}

static int write_file(int fd, int count)
{
    int n, offset = 0;
    while (offset < count) {
        n = write(fd, output + offset, count - offset);
        if (n <= 0) {
            if (n == 0)
                errno = EIO;
            return -1;
        }
        offset += n;
        received += n;
    }
    return 0;
}

static int exchange(int in, int out, unsigned ticks)
{
    int pending = 0, offset = 0, n, flags;
    unsigned last = (unsigned)clock();
    unsigned char txending = 0, rxdone = 0, progress;
    for (;;) {
        if (interrupted) {
            errno = EINTR;
            return -1;
        }
        flags = net_poll();
        if (flags < 0)
            return -1;
        if (flags & NET_POLL_NVAL) {
            errno = ENOTCONN;
            return -1;
        }
        progress = 0;
        if ((!rxdone && (flags & NET_POLL_IN)) || (flags & NET_POLL_ERR)) {
            n = net_read(output, sizeof output);
            if (n < 0 || (n > 0 && write_file(out, n) < 0))
                return -1;
            rxdone = n == 0;
            progress = 1;
        }
        if (rxdone && (flags & NET_POLL_FIN))
            return 0;
        if (!txending && (flags & NET_POLL_OUT)) {
            if (!pending) {
                pending = read(in, input, sizeof input);
                if (pending < 0)
                    return -1;
                offset = 0;
            }
            if (pending) {
                n = net_write(input + offset, pending);
                if (n < 0)
                    return -1;
                sent += n;
                offset += n;
                pending -= n;
                if (n)
                    progress = 1;
            } else {
                if (net_shutdown_write() < 0)
                    return -1;
                txending = progress = 1;
            }
        }
        if (progress) {
            last = (unsigned)clock();
        } else {
            if ((unsigned)((unsigned)clock() - last) >= ticks) {
                errno = ETIMEDOUT;
                return -1;
            }
            if (usleep(33333UL) < 0) {
                maux_sigdispatch();
                return -1;
            }
        }
    }
}

int main(int argc, char **argv)
{
    int in = -1, out = -1, c, error = 0;
    unsigned ticks = 1800, irqs, over, drops;
    unsigned long seconds, begin;
    unsigned char status = 0, verbose = 0;
    char *end;
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs("usage: anc [-v] [-t seconds] tcp://host:port input output\n", stderr);
        return 0;
    }
    while ((c = getopt(argc, argv, "t:v")) != -1) {
        if (c == 'v') {
            verbose = 1;
        } else if (c == 't') {
            seconds = strtoul(optarg, &end, 10);
            if (*end || !seconds || seconds > 600)
                goto usage;
            ticks = (unsigned)(seconds * 60);
        } else {
            goto usage;
        }
    }
    if (argc - optind != 3 || strncmp(argv[optind], "tcp://", 6))
        goto usage;
    if (signal(SIGINT, on_signal) == SIG_ERR || signal(SIGTERM, on_signal) == SIG_ERR)
        goto failed;
    net_set_timeout(ticks);
    begin = clock();
    in = open(argv[optind + 1], O_RDONLY);
    if (in < 0 || net_open(argv[optind]) < 0)
        goto failed;
    out = open(argv[optind + 2], O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (out < 0 || exchange(in, out, ticks) < 0 || net_close() < 0)
        goto failed;
    goto cleanup;

failed:
    error = errno;
    status = net_error();
    net_cancel();
cleanup:
    if (in >= 0)
        close(in);
    if (out >= 0 && close(out) < 0 && !error)
        error = errno;
    if (error)
        fprintf(stderr, "anc: %s (status %u)\n", strerror(error), status);
    if (verbose && (in >= 0 || out >= 0)) {
        fprintf(stderr, "anc: tx %lu rx %lu, %lu ticks, %lu frames\n", sent, received, clock() - begin, net_frames());
        if (net_serial_stats(&irqs, &over, &drops) == 0)
            fprintf(stderr, "SSC: %u IRQs, %u overruns, %u drops\n", irqs, over, drops);
    }
    result(2, error != 0);
    return error ? 1 : 0;

usage:
    fputs("usage: anc [-v] [-t seconds] tcp://host:port input output\n", stderr);
    result(2, 1);
    return 2;
}

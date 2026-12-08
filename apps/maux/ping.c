/* ping -- M6 LAN reachability probe for maux (netgw CmdPing).
 *
 *   ping [-c count] [-p port] [-i ticks] host
 *
 * Unprivileged: the gateway does a TCP-connect RTT probe (no raw sockets,
 * no root). Default 4 probes, port 80, 60 ticks (~1 s) between probes.
 * Ctrl-C prints partial stats. Exit 0 if any reply arrived, 1 if none,
 * 2 on a usage error.
 *
 * Uses maux_poll(0, deadline) between probes (the console fd is NOT pollable
 * on maux). Pure CLI/stats logic lives in ping_fmt.h.
 */
#include <errno.h>
#include <maux.h>
#include <net.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ping_fmt.h"

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static void usage(void)
{
    fprintf(stderr, "usage: ping [-c count] [-p port] [-i ticks] host\n");
}

int main(int argc, char *argv[])
{
    const char *host = 0, *port_opt = 0;
    long count = 4, interval = 60;
    char target[PING_TARGET_MAX];
    struct ping_stats st;
    int i, n;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
            count = atol(argv[++i]);
        else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port_opt = argv[++i];
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            interval = atol(argv[++i]);
        else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            usage();
            return 2;
        } else if (!host)
            host = argv[i];
        else {
            usage();
            return 2;
        }
    }
    if (!host) {
        usage();
        return 2;
    }
    if (count < 1 || count > 1000 || interval < 0 || interval > 600) {
        usage();
        return 2;
    }
    if (ping_normalize_target(host, port_opt, target, sizeof target) != 0) {
        fprintf(stderr, "ping: bad target '%s'\n", host);
        return 2;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    ping_stats_init(&st);
    printf("PING %s\n", target);

    n = (int)count;
    for (i = 0; i < n && !stop; ++i) {
        unsigned rtt = 0;
        char line[128];
        if (net_ping(target, &rtt) == 0) {
            ping_stats_record_ok(&st, rtt);
            ping_format_probe(line, sizeof line, target, (unsigned)(i + 1), 1, rtt);
        } else {
            ping_stats_record_fail(&st);
            ping_format_probe(line, sizeof line, target, (unsigned)(i + 1), 0, 0);
        }
        printf("%s\n", line);
        fflush(stdout);
        if (i + 1 < n)
            maux_poll(0, (unsigned long)clock() + (unsigned long)interval);
    }

    {
        char sum[192];
        ping_format_summary(sum, sizeof sum, &st);
        printf("%s\n", sum);
    }
    return st.rx > 0 ? 0 : 1;
}

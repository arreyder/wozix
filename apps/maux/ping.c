/* ping -- M6 LAN reachability probe for maux.
 *
 *   ping [-c count] [-p port] [-i ticks] [-I | -T] host
 *
 * Two modes. With -T (or a host:port, or a name, or no netd): the classic
 * unprivileged gateway TCP-connect probe (netd CmdPing; no raw sockets,
 * no root). With -I, or automatically for a bare IP while netd state is
 * present, real ICMP Echo Requests go out through netd and the tap log is
 * watched for the matching echo reply. Default 4 probes, port 80,
 * 60 ticks (~1 s) between probes. Ctrl-C prints partial stats.
 * Exit 0 if any reply arrived, 1 if none, 2 on a usage error.
 *
 * Uses maux_poll(0, deadline) between probes (the console fd is NOT pollable
 * on maux). Pure CLI/stats/mode logic lives in ping_fmt.h.
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../os/maux/netd/netd_ipc.h"

#include "ping_fmt.h"

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static void usage(void)
{
    fprintf(stderr, "usage: ping [-c count] [-p port] [-i ticks] [-I | -T] host\n"
                    "  -I: force ICMP echo via netd (needs a bare IPv4 address)\n"
                    "  -T: force the gateway TCP-connect probe\n");
}

/* Queue one ICMP echo request with netd and wait up to wait_ticks for the
 * matching echo reply in the tap log. Returns round-trip ms, or -1 on no
 * reply. The id/seq pair is unique per probe, so stale tap lines cannot
 * match; a rotated-away tap just reads as a loss. */
static int ping_icmp_once(const char *ip, unsigned id, unsigned seq, long wait_ticks)
{
    static char line[512];
    static unsigned char pkt[1200];
    static char tap[8192];
    netd_req r;
    int n, fd;
    struct maux_tickinfo tick;
    unsigned long t0, deadline;

    memset(&r, 0, sizeof r);
    r.kind = NETD_REQ_PING;
    if (!ip4_parse_dotted(ip, &r.dst))
        return -1;
    r.id = id;
    r.seq = seq;
    r.plen = 0;
    n = netd_req_format(&r, line, sizeof line);
    if (n <= 0)
        return -1;
    fd = open(NETD_REQ_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    if (write(fd, line, (unsigned)n) != n) {
        close(fd);
        return -1;
    }
    close(fd);
    if (maux_tick(&tick) != 0)
        return -1;
    t0 = tick.ticks;
    deadline = t0 + (wait_ticks > 0 ? (unsigned long)wait_ticks : 0UL);
    for (;;) {
        int tx = 0, plen, noff;
        unsigned long now;

        fd = open(NETD_TAP_PATH, O_RDONLY);
        if (fd >= 0) {
            int tn = read(fd, tap, (int)sizeof tap - 1);
            close(fd);
            if (tn > 0) {
                noff = 0;
                tap[tn] = '\0';
                for (;;) {
                    int rc;
                    plen = (int)sizeof pkt;
                    rc = netd_tap_next(tap, tn, &noff, &tx, pkt, &plen);
                    if (rc != 1)
                        break;
                    if (tx)
                        continue;
                    if (!ping_icmp_match(pkt, plen, id, seq))
                        continue;
                    if (maux_tick(&tick) != 0)
                        return -1;
                    return (int)((tick.ticks - t0) * 1000UL / 60UL);
                }
            }
        }
        if (maux_tick(&tick) != 0)
            return -1;
        now = tick.ticks;
        if (now >= deadline)
            break;
        if (maux_poll(0, now + 6) < 0 && errno != EINTR)
            break;
    }
    return -1;
}

/* netd is "present" when its config is readable; the daemon itself may or
 * may not be running, but a dead netd just reads as lost probes. */
static int netd_present(void)
{
    int fd = open(NETD_CONF_PATH, O_RDONLY);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
}

int main(int argc, char *argv[])
{
    const char *host = 0, *port_opt = 0;
    long count = 4, interval = 60;
    int force_icmp = 0, force_tcp = 0, mode = PING_MODE_TCP;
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
        else if (strcmp(argv[i], "-I") == 0)
            force_icmp = 1;
        else if (strcmp(argv[i], "-T") == 0)
            force_tcp = 1;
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
    {
        int has_port = port_opt != 0 || strchr(host, ':') != 0;
        mode = ping_pick_mode(force_icmp, force_tcp, has_port,
                              ping_is_ipv4(host), netd_present());
        if (mode < 0) {
            usage();
            return 2;
        }
        if (force_icmp && port_opt) {
            fprintf(stderr, "ping: -p is a TCP-gateway option (ICMP has no ports)\n");
            return 2;
        }
        if (mode == PING_MODE_ICMP && !ping_is_ipv4(host)) {
            fprintf(stderr, "ping: -I needs an IPv4 address (the gateway resolves names)\n");
            return 2;
        }
    }
    if (ping_normalize_target(host, port_opt, target, sizeof target) != 0) {
        fprintf(stderr, "ping: bad target '%s'\n", host);
        return 2;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    ping_stats_init(&st);
    if (mode == PING_MODE_ICMP)
        printf("PING %s (icmp via netd)\n", host);
    else
        printf("PING %s\n", target);

    n = (int)count;
    for (i = 0; i < n && !stop; ++i) {
        unsigned rtt = 0;
        char line[128];
        if (mode == PING_MODE_ICMP) {
            /* A fresh id per probe (tick ^ pid ^ seq): stale tap lines and
             * other ping runs cannot match our replies. */
            struct maux_tickinfo tick;
            unsigned long now = 0;
            int ms;
            if (maux_tick(&tick) == 0)
                now = tick.ticks;
            ms = ping_icmp_once(host,
                                (unsigned)((now ^ ((unsigned long)getpid() << 8) ^ (unsigned)(i + 1) * 7919UL) & 0xFFFFu),
                                (unsigned)(i + 1), interval);
            if (ms >= 0) {
                ping_stats_record_ok(&st, (unsigned)ms);
                ping_format_probe(line, sizeof line, host, (unsigned)(i + 1), 1, (unsigned)ms);
            } else {
                ping_stats_record_fail(&st);
                ping_format_probe(line, sizeof line, host, (unsigned)(i + 1), 0, 0);
            }
        } else if (net_ping(target, &rtt) == 0) {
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

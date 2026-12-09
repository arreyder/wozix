/* nc -- netcat-lite over the maux host gateway (A2-648).
 *
 *   nc <host> <port>        open a TCP connection on the gateway and pump
 *   nc -z <host> <port>     reachability check (open, then close)
 *   nc -u <host> <port>     send one stdin datagram (<192 B) via net_send_udp
 *
 * Everything goes through the gateway's documented net.h surface, so it is a
 * userland client like httpget/telnet: no kernel bytes, and the UDP path is a
 * separate object (net_udp.o) that non-callers do not link. */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <net.h>

#include "../../os/maux/netd/netd_ipc.h"
#include "nc_core.h"

/* ---- netd native-TCP path (A2-715) ---- */

/* netd is "present" when its config is readable (ping.c pattern). */
static int netd_present(void)
{
    int fd = open(NETD_CONF_PATH, O_RDONLY);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
}

/* One NETD_REQ_TCP transaction. Returns 1 when the daemon completed it
 * (rx/rxlen filled), 0 when the native path does not apply (no netd,
 * host not an IPv4 literal, or tx over the 600-byte cap) so the caller
 * falls back to the a2netgw gateway, and -1 when netd is present but
 * the transaction failed (status/errno set; authoritative). The reply
 * file name carries a per-process unique tag; any stale reply is
 * unlinked before the request is written. */
static int netd_tcp_once(const char *ip, unsigned port,
                         const unsigned char *tx, int txlen,
                         unsigned char *rx, int *rxlen, int *status, int *err)
{
    static char line[1400];
    static char rbuf[4300];
    static netd_tcp_reply rep;
    static unsigned tagseq;
    netd_req r;
    char tag[16], rpath[128];
    struct maux_tickinfo tick;
    unsigned long deadline;
    int n, fd;

    *rxlen = 0;
    *status = NETD_TCP_ERR_DOWN;
    *err = 0;
    if (!netd_present())
        return 0;
    if (txlen < 0 || txlen > NETD_TCP_TX_MAX)
        return 0;
    memset(&r, 0, sizeof r);
    if (!ip4_parse_dotted(ip, &r.dst))
        return 0;
    r.kind = NETD_REQ_TCP;
    r.dport = (unsigned short)port;
    if (txlen > 0) {
        memcpy(r.payload, tx, (size_t)txlen);
        r.plen = txlen;
    }
    snprintf(tag, sizeof tag, "t%up%u", port, tagseq++ & 0xFFFFu);
    strcpy(r.tag, tag);
    strcpy(rpath, netd_tcp_reply_path(tag));
    (void)remove(rpath);
    n = netd_req_format(&r, line, sizeof line);
    if (n <= 0)
        return 0;
    fd = open(NETD_REQ_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return 0;
    if (write(fd, line, (unsigned)n) != n) {
        close(fd);
        return 0;
    }
    close(fd);
    if (maux_tick(&tick) != 0)
        return -1;
    deadline = tick.ticks + 60UL * 30UL;   /* daemon budget is ~18 s */
    for (;;) {
        unsigned long now;
        fd = open(rpath, O_RDONLY);
        if (fd >= 0) {
            int rn = read(fd, rbuf, (int)sizeof rbuf - 1);
            close(fd);
            if (rn > 0 && netd_tcp_reply_parse(rbuf, rn, &rep)) {
                *status = rep.status;
                *err = rep.err;
                if (rep.status == 0) {
                    *rxlen = rep.dlen;
                    if (rep.dlen > 0)
                        memcpy(rx, rep.data, (size_t)rep.dlen);
                    return 1;
                }
                return -1;
            }
        }
        if (maux_tick(&tick) != 0)
            return -1;
        now = tick.ticks;
        if (now >= deadline) {
            *status = NETD_TCP_ERR_TIMEOUT;
            *err = ETIMEDOUT;
            return -1;
        }
        if (maux_poll(0, now + 6) < 0 && errno != EINTR)
            return -1;
    }
}

static void usage(void)
{
    fputs("usage: nc [-u] [-z] <host> <port>\n", stderr);
}

int main(int argc, char *argv[])
{
    int udp = 0, z = 0, i = 1;
    const char *host, *portstr;
    unsigned port;
    char spec[300];

    for (; i < argc; ++i) {
        if (strcmp(argv[i], "-u") == 0)
            udp = 1;
        else if (strcmp(argv[i], "-z") == 0)
            z = 1;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "nc: unknown option %s\n", argv[i]);
            usage();
            return 2;
        } else
            break;
    }
    if (argc - i != 2) {
        usage();
        return 2;
    }
    host = argv[i];
    portstr = argv[i + 1];
    if (!nc_host_ok(host) || !nc_port(portstr, &port)) {
        fputs("nc: bad host or port\n", stderr);
        return 2;
    }
    if (nc_spec(spec, sizeof spec, host, port, udp) != 0) {
        fputs("nc: address too long\n", stderr);
        return 2;
    }

    if (udp) {
        /* net_send_udp wants bare "host:port"; skip the "udp://" scheme. */
        char buf[192];
        int n = (int)read(0, buf, sizeof buf);
        if (net_send_udp(spec + 6, buf, n > 0 ? (unsigned)n : 0u) < 0) {
            perror("nc");
            return 1;
        }
        return 0;
    }

    if (z) {                            /* reachability: connected, done */
        unsigned char zrx[16];
        int zlen = 0, st = 0, er = 0, rc = netd_tcp_once(host, port, 0, 0,
                                                         zrx, &zlen, &st, &er);
        if (rc > 0)
            return 0;
        if (rc < 0) {
            fprintf(stderr, "nc: connect %s:%u failed (%d)\n", host, port, er);
            return 1;
        }
        if (net_open(spec) < 0) {
            perror("nc");
            return 1;
        }
        net_close();
        return 0;
    }

    /* Native netd path (A2-715): one-shot — the first stdin chunk
     * (up to the 600-byte NETD_REQ_TCP cap) is the whole transaction
     * and the reply is printed. Falls through to the gateway pump
     * (reusing the already-read chunk) when netd is absent. */
    {
        char first[NETD_TCP_TX_MAX];
        int flen = (int)read(0, first, sizeof first);
        static unsigned char resp[NETD_TCP_RX_MAX];
        int resplen = 0, st = 0, er = 0, rc;

        if (flen < 0)
            flen = 0;
        rc = netd_tcp_once(host, port, (const unsigned char *)first, flen,
                           resp, &resplen, &st, &er);
        if (rc > 0) {
            if (resplen > 0 && write(1, resp, (unsigned)resplen) < 0)
                return 1;
            return 0;
        }
        if (rc < 0) {
            fprintf(stderr, "nc: connect %s:%u failed (%d)\n", host, port, er);
            return 1;
        }
        if (net_open(spec) < 0) {
            perror("nc");
            return 1;
        }
        if (flen > 0 && net_write(first, (unsigned)flen) < 0) {
            perror("nc");
            net_close();
            return 1;
        }
        for (;;) {
            char buf[128];
            int n = (int)read(0, buf, sizeof buf);

            if (n > 0) {
                if (net_write(buf, (unsigned)n) < 0) {
                    perror("nc");
                    break;
                }
            } else {
                net_shutdown_write();
            }
            {
                int r = net_read(buf, sizeof buf);
                if (r > 0) {
                    if (write(1, buf, (unsigned)r) < 0)
                        break;
                } else if (r == 0) {
                    break;              /* EOF */
                } else {
                    perror("nc");
                    break;
                }
            }
            if (n <= 0)
                break;                  /* stdin closed: half-close, then drain */
        }
        net_close();
        return 0;
    }
}

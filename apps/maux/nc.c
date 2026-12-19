/* nc -- netcat-lite (A2-648; chip sockets A2-992).
 *
 *   nc <host> <port>        open a TCP connection on the gateway and pump
 *   nc -z <host> <port>     reachability check (open, then close)
 *   nc -u <host> <port>     send one stdin datagram (<192 B)
 *
 * To a dotted IPv4 host on a machine with chip sockets (<ksock.h>) all three go straight to
 * the chip; --netd takes the old path (netd, else the gateway), --direct fails where the chip
 * cannot be used. On the chip stdin is sent while the reply is read; once stdin ends, nc
 * leaves when the peer closes, or after 3 s of quiet (30 s if it has said nothing).
 *
 * Everything goes through the gateway's documented net.h surface, so it is a
 * userland client like httpget/telnet: no kernel bytes, and the UDP path is a
 * separate object (net_udp.o) that non-callers do not link. */
#include <errno.h>
#include <fcntl.h>
#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <net.h>

#include "../../os/maux/netd/netd_ipc.h"
#include "ksockcli.h"
#include "nc_core.h"

/* The netd path writes its request and then reads the reply, and the chip path uses neither:
 * one buffer does for all three (A2-992: with them apart, nc had 1 KB of stack room). */
static union {
    char line[1400];
    char rbuf[4300];
    struct {
        char out[512], in[512];
    } pump;
} nbuf;
static netd_tcp_reply rep;              /* the daemon's decoded answer */

#define NC_LINGER 180UL         /* ticks of quiet after a reply, once stdin has ended */

static int failed(void)
{
    fprintf(stderr, "nc: errno %d\n", errno);
    return 1;
}

/* stdin to the socket and the socket to stdout, neither waiting for the other: a peer that
 * echoes stops reading when we stop reading it. */
static int pump(int fd)
{
    char *out = nbuf.pump.out, *in = nbuf.pump.in;
    unsigned long quiet = kc_now(), until;
    unsigned off = 0, len = 0;
    int open_in = 1, got = 0, n, r;
    unsigned char mask;

    fcntl(fd, F_SETFL, O_NONBLOCK);
    for (;;) {
        mask = (unsigned char)(1u << fd);
        if (open_in && !len)
            mask |= 1;
        until = len ? kc_now() + 2          /* writability is asked, not woken on */
                    : open_in ? 0 : quiet + (got ? NC_LINGER : KC_WAIT);
        r = maux_poll(mask, until);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            if (errno != EINVAL || !open_in)
                return failed();
            open_in = 0;                    /* there is no stdin */
            continue;
        }
        if (r & (1u << fd)) {
            n = (int)read(fd, in, sizeof nbuf.pump.in);
            if (n == 0)
                return 0;                   /* the peer closed */
            if (n < 0 && errno != EAGAIN)
                return failed();
            if (n > 0) {
                got = 1;
                quiet = kc_now();
                if (write(1, in, (unsigned)n) < 0)
                    return 1;
            }
        }
        if (!len && open_in && (r & 1)) {
            n = (int)read(0, out, sizeof nbuf.pump.out);
            if (n > 0) {
                off = 0;
                len = (unsigned)n;
            } else {
                open_in = 0;
            }
            quiet = kc_now();
        }
        if (len) {
            n = (int)write(fd, out + off, len);
            if (n < 0 && errno != EAGAIN)
                return failed();
            if (n > 0) {
                off += (unsigned)n;
                len -= (unsigned)n;
                quiet = kc_now();
            }
        } else if (!r && !open_in) {
            if (got)
                return 0;
            errno = ETIMEDOUT;
            return failed();
        }
    }
}

/* one datagram, and gone only when the chip has sent it: a close can overtake ARP */
static int chip_datagram(int fd, const char *buf, unsigned n)
{
    unsigned long end = kc_now() + 60;
    int st;
    if (n && write(fd, buf, n) != (int)n)
        return failed();
    do {
        st = ksock_status(fd);
    } while (st >= 0 && !(st & (KSOCK_OUT | KSOCK_ERR)) && kc_now() < end);
    close(fd);
    return 0;
}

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
 * (rep filled), 0 when the native path does not apply (no netd,
 * host not an IPv4 literal, or tx over the 600-byte cap) so the caller
 * falls back to the a2netgw gateway, and -1 when netd is present but
 * the transaction failed (status/errno set; authoritative). The reply
 * file name carries a per-process unique tag; any stale reply is
 * unlinked before the request is written. */
static int netd_tcp_once(const char *ip, unsigned port,
                         const unsigned char *tx, int txlen,
                         int *status, int *err)
{
    static unsigned tagseq;
    netd_req r;
    char tag[16], rpath[128];
    struct maux_tickinfo tick;
    unsigned long deadline;
    int n, fd;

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
    n = netd_req_format(&r, nbuf.line, sizeof nbuf.line);
    if (n <= 0)
        return 0;
    fd = open(NETD_REQ_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return 0;
    if (write(fd, nbuf.line, (unsigned)n) != n) {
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
            int rn = read(fd, nbuf.rbuf, (int)sizeof nbuf.rbuf - 1);
            close(fd);
            if (rn > 0 && netd_tcp_reply_parse(nbuf.rbuf, rn, &rep)) {
                *status = rep.status;
                *err = rep.err;
                if (rep.status == 0)
                    return 1;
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
    fputs("usage: nc [-u] [-z] [--direct|--netd] <host> <port>\n", stderr);
}

int main(int argc, char *argv[])
{
    int udp = 0, z = 0, i = 1, only = 0, chip, open_in;
    const char *host, *portstr;
    unsigned port;
    char spec[300];

    for (; i < argc; ++i) {
        if (strcmp(argv[i], "-u") == 0)
            udp = 1;
        else if (strcmp(argv[i], "-z") == 0)
            z = 1;
        else if (strcmp(argv[i], "--direct") == 0)
            only = 'd';
        else if (strcmp(argv[i], "--netd") == 0)
            only = 'n';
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

    chip = KC_NONE;
    if (only != 'n') {
        chip = kc_open(udp ? KSOCK_UDP : KSOCK_TCP, host, port);
        if (chip == -1 || (chip == KC_NONE && only == 'd')) {
            fprintf(stderr, "nc: connect %s:%u failed (errno %d)\n", host, port,
                    chip == -1 ? errno : ENODEV);
            return 1;
        }
    }

    if (udp) {
        /* net_send_udp wants bare "host:port"; skip the "udp://" scheme. */
        char buf[192];
        int n = (int)read(0, buf, sizeof buf);
        if (chip >= 0)
            return chip_datagram(chip, buf, n > 0 ? (unsigned)n : 0u);
        if (net_send_udp(spec + 6, buf, n > 0 ? (unsigned)n : 0u) < 0)
            return failed();
        return 0;
    }

    if (chip >= 0) {
        if (!z)
            return pump(chip);
        close(chip);
        return 0;
    }

    if (z) {                            /* reachability: connected, done */
        int st = 0, er = 0, rc = netd_tcp_once(host, port, 0, 0, &st, &er);
        if (rc > 0)
            return 0;
        if (rc < 0) {
            fprintf(stderr, "nc: connect %s:%u failed (%d)\n", host, port, er);
            return 1;
        }
        if (net_open(spec) < 0) {
            return failed();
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
        int st = 0, er = 0, rc;

        if (flen < 0)
            flen = 0;
        rc = netd_tcp_once(host, port, (const unsigned char *)first, flen, &st, &er);
        if (rc > 0) {
            if (rep.dlen > 0 && write(1, rep.data, (unsigned)rep.dlen) < 0)
                return 1;
            return 0;
        }
        if (rc < 0) {
            fprintf(stderr, "nc: connect %s:%u failed (%d)\n", host, port, er);
            return 1;
        }
        if (net_open(spec) < 0) {
            return failed();
        }
        if (flen > 0 && net_write(first, (unsigned)flen) < 0) {
            (void)failed();
            net_close();
            return 1;
        }
        /* A2-992: once stdin has ended, drain: this left after one read, so anything past
         * the first chunk of a reply was lost */
        for (open_in = 1;;) {
            char buf[128];
            int n = open_in ? (int)read(0, buf, sizeof buf) : 0;

            if (n > 0) {
                if (net_write(buf, (unsigned)n) < 0) {
                    (void)failed();
                    break;
                }
            } else if (open_in) {
                open_in = 0;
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
                    (void)failed();
                    break;
                }
            }
        }
        net_close();
        return 0;
    }
}

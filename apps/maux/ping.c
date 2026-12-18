/* ping -- M6 LAN reachability probe for maux.
 *
 *   ping [-c count] [-p port] [-i ticks] [-I | -T] [-S] host
 *
 * Three paths. A bare host (no port) is a real unprivileged IPv4 ICMP Echo:
 * through netd's tap path when netd is present and the host is a literal
 * IPv4 (-I forces this), otherwise through the serial gateway (netd CmdPing),
 * which resolves the name and sends the echo itself. An explicit port
 * ("host:port" or -p) is the classic unprivileged TCP-connect probe; -T
 * forces that probe (and its default :80). On a machine whose socket chip
 * (W5100) the kernel driver found at boot, a literal IPv4 connects on the
 * chip itself (ksock): the serial line is not used for it at all. No port
 * is ever appended silently.
 *
 * A2-1249: the serial a2netgw line is never the silent fallback. With a
 * chip present the serial gateway needs -S; a serial console in polled use
 * (getty holds the SSC) refuses either way, with a clear message and exit 2
 * instead of stomping the terminal. MAUX_NET_BACKEND=netd counts as an
 * explicit request too (the SDK's raw-socket opt-in says the same). Default
 * 4 probes, 60 ticks (~1 s) between probes. Ctrl-C prints partial stats.
 * Exit 0 if any reply arrived, 1 if none, 2 on a usage or refused-transport
 * error.
 *
 * Uses maux_poll(0, deadline) between probes (the console fd is NOT pollable
 * on maux). Pure CLI/stats/mode logic lives in ping_fmt.h.
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <ksock.h>
#include <maux.h>
#include <net.h>
#include <resolve_core.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../os/maux/netd/netd_ipc.h"

#include "ping_fmt.h"
#include "ssc_core.h"
#include "ssc_slot.h"

/* A2-698: minimum tick budget for one reply. The host's lead-in and pacing
 * are real time while the harness runs the guest clock ~14x faster, so the
 * old one-interval (60 tick) wait expired long before the reply was written
 * to the tap. A2-713 keeps a full margin over the a2slipd's four spaced
 * copies (the last lands near 20 guest seconds), and 1800 ticks (30 guest s)
 * also leaves room for a miss inside the harness's 600 s guest run: A2-709's
 * 7200-tick misses alone consumed the budget and cut the smoke's tail checks
 * off. The scan still returns on the first match. */
#define PING_REPLY_WAIT_MIN 1800L

/* A2-1249: a chip connect probe gets the same 30 guest-second budget as one
 * reply; a refused or dead port reports long before the deadline. */
#define PING_CHIP_WAIT 1800u

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static void usage(FILE *out)
{
    fprintf(out, "usage: ping [-c count] [-p port] [-i ticks] [-I | -T] [-S] host\n"
                 "  host:      real ICMP echo (the chip when present, else netd/gateway)\n"
                 "  host:port: TCP-connect reachability probe\n"
                 "  -I: force ICMP echo via netd (needs a bare IPv4 address)\n"
                 "  -T: force the TCP-connect probe (default port 80; the chip when present)\n"
                 "  -S: use the serial a2netgw line explicitly (default: refused when\n"
                 "      getty holds the serial console)\n"
                 "  -h/--help: show this help and exit 0\n");
}

/* Queue one ICMP echo request with netd and wait up to wait_ticks for the
 * matching echo reply in the tap log. Returns round-trip ms, or -1 on no
 * reply. The id/seq pair is unique per probe, so stale tap lines cannot
 * match; a rotated-away tap just reads as a loss. */
static int ping_icmp_once(const char *ip, unsigned id, unsigned seq, long wait_ticks)
{
    static char line[256];
    static unsigned char pkt[512];
    static char tap[512];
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
    if (wait_ticks < PING_REPLY_WAIT_MIN)
        wait_ticks = PING_REPLY_WAIT_MIN;
    deadline = t0 + (wait_ticks > 0 ? (unsigned long)wait_ticks : 0UL);
    for (;;) {
        int tx = 0, plen, noff;
        unsigned long now;

        {
            int tn = netd_tap_read_recent(NETD_TAP_PATH, tap, (int)sizeof tap);
            if (tn > 0) {
                noff = 0;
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
        /* A poll error must not cut the wait short -- the deadline is the
         * only exit that may lose a reply. A mask of 0 is a pure sleep; if
         * the kernel refuses it, re-scan in a hot loop instead. */
        (void)maux_poll(0, now + 6);
    }
    fprintf(stderr, "ping: no reply for seq=%u within %ld ticks\n",
            seq, (long)wait_ticks);
    return -1;
}

/* A2-1613: chip-only resolution without linking resolve.o (its text and
 * statics overflow ping's flat image; only the header-pure helpers from
 * <resolve_core.h> come in): literal -> /etc/hosts -> DNS A query over the
 * chip's UDP sockets to the first nameserver in /etc/resolv.conf. The
 * serial gateway is never touched. 0 with ip[4] set, or -1. */
static int ping_read_file(const char *path, char *buf, unsigned cap)
{
    int fd = open(path, O_RDONLY), n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, (int)cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

static int ping_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == *b;
}

/* One whitespace-delimited token from text[*pos..eol] into tok; returns
 * its length, or 0 at end of line. '#' starts a comment. */
static int ping_tok(const char *text, int eol, int *pos, char *tok, unsigned cap)
{
    int i = *pos, n = 0;
    while (i < eol && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r'))
        i++;
    if (i >= eol || text[i] == '#') { *pos = eol; return 0; }
    while (i < eol && text[i] != ' ' && text[i] != '\t' && text[i] != '\r') {
        if ((unsigned)n + 1 < cap) tok[n++] = text[i];
        i++;
    }
    tok[n] = '\0';
    *pos = i;
    return n;
}

static int ping_resolve_chip(const char *host, unsigned char ip[4])
{
    static char text[512];
    static unsigned char pkt[160];
    ip4_addr a;
    struct maux_tickinfo tick;
    unsigned id;
    int n;

    if (ip4_parse_dotted(host, &a)) {
        ip4t_bytes(a, ip);
        return 0;
    }
    /* /etc/hosts: "address name [name...]" per line. */
    n = ping_read_file("/etc/hosts", text, sizeof text);
    if (n > 0) {
        int pos = 0;
        while (pos < n) {
            int eol = pos, p;
            char tok[64];
            ip4_addr ha;
            while (eol < n && text[eol] != '\n') eol++;
            p = pos;
            if (ping_tok(text, eol, &p, tok, sizeof tok) > 0 &&
                ip4_parse_dotted(tok, &ha)) {
                while (ping_tok(text, eol, &p, tok, sizeof tok) > 0) {
                    if (ping_eq_ci(tok, host)) {
                        ip4t_bytes(ha, ip);
                        return 0;
                    }
                }
            }
            pos = eol + 1;
        }
    }
    /* /etc/resolv.conf: first "nameserver <ip>" wins (no search domains:
     * query the name as given). */
    n = ping_read_file("/etc/resolv.conf", text, 256);
    if (n <= 0)
        return -1;
    {
        unsigned char nsb[4];
        int pos = 0, have_ns = 0;
        while (pos < n && !have_ns) {
            int eol = pos, p;
            char tok[64];
            while (eol < n && text[eol] != '\n') eol++;
            p = pos;
            if (ping_tok(text, eol, &p, tok, sizeof tok) > 0 &&
                ping_eq_ci(tok, "nameserver") &&
                ping_tok(text, eol, &p, tok, sizeof tok) > 0 &&
                ip4_parse_dotted(tok, &a)) {
                ip4t_bytes(a, nsb);
                have_ns = 1;
            }
            pos = eol + 1;
        }
        if (!have_ns)
            return -1;
        if (maux_tick(&tick) == 0)
            id = (unsigned)(tick.ticks ^ ((unsigned long)getpid() << 8) ^
                            (tick.ticks >> 7)) & 0xFFFFu;
        else
            id = 0x1234u;
        {
            int qn = rc_dns_build_a(host, id, pkt, (int)sizeof pkt);
            unsigned long deadline = 0;
            int fd;
            if (qn < 0)
                return -1;
            fd = ksock_open(KSOCK_UDP, nsb, 53, 0);
            if (fd < 0)
                return -1;
            if (write(fd, pkt, (unsigned)qn) != qn) {
                close(fd);
                return -1;
            }
            if (maux_tick(&tick) == 0)
                deadline = tick.ticks + 240UL;
            for (;;) {
                unsigned char mask = (unsigned char)(1u << fd);
                int pr = maux_poll(mask, deadline);
                int rlen;
                if (pr <= 0) {
                    if (maux_tick(&tick) == 0 && tick.ticks < deadline)
                        continue;
                    break;
                }
                rlen = read(fd, pkt, (int)sizeof pkt);
                if (rlen <= 0)
                    break;
                if (rc_dns_first_a(pkt, rlen, id, host, &a) == 0) {
                    close(fd);
                    ip4t_bytes(a, ip);
                    return 0;
                }
                if (rlen >= 12 && (((unsigned)pkt[0] << 8) | pkt[1]) == id)
                    break;
            }
            close(fd);
        }
    }
    return -1;
}

/* A2-1613: one real ICMP echo on the W5100 chip itself (KSOCK_IPRAW:
 * Sn_MR_IPRAW + Sn_PROTO=ICMP in the driver). fd is an open IPRAW socket
 * to ip4; send the echo request built by ping_icmp_build, then read ICMP
 * messages (the driver strips the chip's 6-byte IPRAW header) until the matching reply arrives or the bounded wait
 * (PING_REPLY_WAIT_MIN ticks, 16-bit safe) expires. Returns RTT ms, or -1. */
static int ping_chip_icmp_once(int fd, unsigned id, unsigned seq)
{
    static unsigned char msg[64];
    static unsigned char pkt[192];
    static const unsigned char payload[32] = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
        16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    };
    struct maux_tickinfo tick;
    unsigned long t0, deadline;
    int n;

    n = ping_icmp_build(msg, sizeof msg, id, seq, payload, sizeof payload);
    if (n <= 0)
        return -1;
    if (maux_tick(&tick) != 0)
        return -1;
    t0 = tick.ticks;
    deadline = t0 + (unsigned long)PING_REPLY_WAIT_MIN;
    if (write(fd, msg, (unsigned)n) != n)
        return -1;
    for (;;) {
        unsigned char mask = (unsigned char)(1u << fd);
        int rlen;

        if (maux_poll(mask, deadline) <= 0) {
            if (maux_tick(&tick) == 0 && tick.ticks < deadline && !stop)
                continue;   /* a poll error must not cut the wait short */
            break;
        }
        rlen = read(fd, pkt, (int)sizeof pkt);
        if (rlen <= 0)
            continue;
        if (!ping_icmp_rx_valid(pkt, rlen, id, seq))
            continue;       /* someone else's datagram: keep waiting */
        if (maux_tick(&tick) != 0)
            return -1;
        return (int)(((tick.ticks - t0) * 1000UL) / 60UL);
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

/* A2-1249: a socket chip answered at boot iff the resident driver logged its
 * slot ("Driver w5100: W5100 slot 3"). That bounded record is the only
 * userland signal that needs no syscall; w5100ctl scans the same tag instead
 * of probing every slot again. An absent or unreadable log means no chip. */
static int chip_present(void)
{
    static const char tag[] = "Driver w5100: W5100 slot ";
    unsigned char buf[96];
    unsigned matched = 0;
    int fd = open("/var/log/dmesg", O_RDONLY);
    int n;

    if (fd < 0)
        return 0;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        int i;
        for (i = 0; i < n; i++) {
            unsigned char c = buf[i] & 0x7F;
            if (matched == sizeof tag - 1) {
                close(fd);
                return c >= '1' && c <= '7';
            }
            matched = c == (unsigned char)tag[matched] ? matched + 1
                                                       : c == (unsigned char)tag[0];
        }
    }
    close(fd);
    return 0;
}

/* A2-1249: the SSC command register names the line's holder (ssc_core.h).
 * netd/pppnetd own it with the receive interrupt off; a polled line (DTR on,
 * receive interrupt disabled -- SSC_CMD_POLLED) is getty's, and a2netgw
 * frames must not run under it. Reading +2 has no side effect. */
static int serial_line_held(void)
{
    int slot = ssc_find();
    unsigned char command;

    if (!slot)
        return 0;
    command = ssc_registers(slot)[SSC_REG_COMMAND];
    return (command & SSC_CMD_DTR) && (command & SSC_CMD_IRD);
}

/* -S explicitly asks for the serial gateway; MAUX_NET_BACKEND=netd is the
 * SDK's opt-in meaning the same (net_raw.c ignores the chip for it). */
static int serial_requested(int flag)
{
    const char *backend = getenv("MAUX_NET_BACKEND");

    return flag || (backend && strcmp(backend, "netd") == 0);
}

int main(int argc, char *argv[])
{
    const char *host = 0, *port_opt = 0;
    long count = 4, interval = 60;
    int force_icmp = 0, force_tcp = 0, serial = 0, mode = PING_MODE_GATEWAY;
    char target[PING_TARGET_MAX];
    unsigned char chip_ip[4];
    unsigned char icmp_ip[4];
    int icmp_fd = -1;
    unsigned chip_port = 0;
    struct ping_stats st;
    int i, n, header = 0;

    for (i = 1; i < argc; ++i) {
        if (ping_is_help(argv[i])) {
            usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
            count = atol(argv[++i]);
        else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port_opt = argv[++i];
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            interval = atol(argv[++i]);
        else if (strcmp(argv[i], "-I") == 0)
            force_icmp = 1;
        else if (strcmp(argv[i], "-T") == 0)
            force_tcp = 1;
        else if (strcmp(argv[i], "-S") == 0)
            serial = 1;
        else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            usage(stderr);
            return 2;
        } else if (!host)
            host = argv[i];
        else {
            usage(stderr);
            return 2;
        }
    }
    if (!host) {
        usage(stderr);
        return 2;
    }
    if (count < 1 || count > 1000 || interval < 0 || interval > 600) {
        usage(stderr);
        return 2;
    }
    serial = serial_requested(serial);
    {
        int has_port = port_opt != 0 || strchr(host, ':') != 0;
        int chip = chip_present();
        int held = serial_line_held();
        mode = ping_pick_mode(force_icmp, force_tcp, has_port,
                              ping_host_is_ipv4(host, port_opt),
                              netd_present(), chip, serial);
        if (mode == PING_MODE_ERR_USAGE) {
            usage(stderr);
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
        if (mode == PING_MODE_GATEWAY &&
            ping_serial_block(chip, held, serial) != PING_SERIAL_OK) {
            char msg[256];
            int rn = ping_format_refusal(msg, sizeof msg,
                                         ping_serial_block(chip, held, serial),
                                         host);

            if (rn > 0)
                (void)!write(2, msg, (unsigned)rn);
            return 2;
        }
    }
    if (ping_build_target(host, port_opt, force_tcp, target, sizeof target) != 0) {
        fprintf(stderr, "ping: bad target '%s'\n", host);
        return 2;
    }
    if (mode == PING_MODE_CHIP &&
        ping_parse_chip_target(target, chip_ip, &chip_port) != 0) {
        fprintf(stderr, "ping: %s: not a chip target\n", target);
        return 2;
    }
    if (mode == PING_MODE_CHIP_ICMP) {
        /* The chip resolves names itself (UDP DNS over ksock); the serial
         * gateway is never touched. A literal IPv4 resolves trivially. */
        if (ping_resolve_chip(host, icmp_ip) != 0) {
            fprintf(stderr, "ping: %s: cannot resolve (no chip DNS answer)\n", host);
            return 2;
        }
        icmp_fd = ksock_open(KSOCK_IPRAW, icmp_ip, 0, 0);
        if (icmp_fd < 0) {
            fprintf(stderr, "ping: no IPRAW socket on the chip (%d)\n", errno);
            return 2;
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    ping_stats_init(&st);

    n = (int)count;
    for (i = 0; i < n && !stop; ++i) {
        unsigned rtt = 0;
        int ok = 0, has_ip = 0;
        unsigned char ip4[4];
        char from[PING_HOST_MAX], line[160];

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
                ok = 1;
                rtt = (unsigned)ms;
            }
            snprintf(from, sizeof from, "%s", host);
        } else if (mode == PING_MODE_CHIP_ICMP) {
            struct maux_tickinfo tick;
            unsigned long now = 0;
            int ms;

            if (maux_tick(&tick) == 0)
                now = tick.ticks;
            ms = ping_chip_icmp_once(icmp_fd,
                                     (unsigned)((now ^ ((unsigned long)getpid() << 8) ^ (unsigned)(i + 1) * 7919UL) & 0xFFFFu),
                                     (unsigned)(i + 1));
            if (ms >= 0) {
                ok = 1;
                rtt = (unsigned)ms;
            }
            has_ip = 1;
            ip4[0] = icmp_ip[0];
            ip4[1] = icmp_ip[1];
            ip4[2] = icmp_ip[2];
            ip4[3] = icmp_ip[3];
            snprintf(from, sizeof from, "%u.%u.%u.%u", ip4[0], ip4[1], ip4[2], ip4[3]);
        } else if (mode == PING_MODE_CHIP) {
            unsigned crtt = 0;

            if (net_ping_chip(chip_ip, chip_port, PING_CHIP_WAIT, &crtt) == 0) {
                ok = 1;
                rtt = crtt;
            } else if (errno == ENODEV || errno == ENOSYS) {
                /* The boot record promised a chip; its driver is gone. */
                fprintf(stderr, "ping: no socket driver for the chip\n");
                return 2;
            }
            snprintf(from, sizeof from, "%s", target);
        } else {
            if (net_ping_ex(target, &rtt, ip4, &has_ip) == 0)
                ok = 1;
            if (has_ip)
                snprintf(from, sizeof from, "%u.%u.%u.%u", ip4[0], ip4[1], ip4[2], ip4[3]);
            else
                snprintf(from, sizeof from, "%s", target);
        }

        if (!header) {
            /* Print the header once the first reply reveals the resolved
             * address, so a name shows "PING name (a.b.c.d)". */
            char hdr[160];
            ping_format_header(hdr, sizeof hdr, host, has_ip ? from : 0);
            printf("%s\n", hdr);
            header = 1;
        }
        if (ok) {
            ping_stats_record_ok(&st, rtt);
            ping_format_probe(line, sizeof line, from, (unsigned)(i + 1), 1, rtt);
        } else {
            ping_stats_record_fail(&st);
            ping_format_probe(line, sizeof line, from, (unsigned)(i + 1), 0, 0);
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
    if (icmp_fd >= 0)
        close(icmp_fd);
    return st.rx > 0 ? 0 : 1;
}

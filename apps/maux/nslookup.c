/* nslookup -- resolve a name through netd (A2-663).
 *
 *   nslookup <name> [server]
 *
 * Builds an RFC 1035 A query, queues it for netd in /var/run/netd.req, then
 * scans netd's tap log for the matching reply and decodes it. The server comes
 * from the argument, else /var/run/netd.conf's dns=, else /etc/resolv.conf.
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../os/maux/netd/dns_core.h"
#include "../../os/maux/netd/netd_ipc.h"

#define NS_FILE_MAX 8192

/* A2-698: how long to keep re-scanning the tap for the reply. The host
 * answers in real time while an unthrottled emulator runs the guest clock
 * far faster, so one immediate read never saw it. */
#define NSL_REPLY_WAIT_TICKS 1800UL

static int read_file(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY), n;
    if (fd < 0)
        return -1;
    n = read(fd, buf, (unsigned)cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

static void write_file(const char *path, const char *buf, int len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    (void)write(fd, buf, (unsigned)len);
    close(fd);
}

/* Case-insensitive equality (DNS names are case-insensitive). */
static int ns_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb + 32);
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* /etc/resolv.conf: the first "nameserver <ip>". */
static int resolv_server(ip4_addr *out)
{
    static char text[512];
    int n = read_file("/etc/resolv.conf", text, sizeof text);
    int i = 0;
    if (n <= 0)
        return 0;
    while (i < n) {
        int eol = i;
        while (eol < n && text[eol] != '\n')
            eol++;
        if (eol - i > 11 && strncmp(text + i, "nameserver ", 11) == 0) {
            char a[32];
            int al = 0;
            int j = i + 11;
            while (j < eol && al < 31)
                a[al++] = text[j++];
            a[al] = '\0';
            return ip4_parse_dotted(a, out);
        }
        i = eol + 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static char req[512], text[NS_FILE_MAX];
    unsigned char q[512], pkt[1200];
    netd_conf conf;
    netd_req r;
    ip4_addr server;
    unsigned id, sport;
    int qn, n, off = 0, i;

    if (argc < 2 || argc > 3) {
        fputs("usage: nslookup <name> [server]\n", stderr);
        return 2;
    }
    netd_conf_default(&conf);
    n = read_file(NETD_CONF_PATH, text, sizeof text);
    if (n > 0)
        (void)netd_conf_parse(text, n, &conf);
    if (argc == 3) {
        if (!ip4_parse_dotted(argv[2], &server)) {
            fputs("nslookup: invalid server address\n", stderr);
            return 2;
        }
    } else if (!resolv_server(&server)) {
        server = conf.dns;
    }

    {
        /* A2-667: the transaction ID and source port must vary per query.
         * A constant id (and the old fixed sport 40000) lets any tap entry
         * or spoofed reply answer any lookup. Mix the 60 Hz tick with the
         * pid the way mktemp mixes its name attempts. */
        struct maux_tickinfo tick;
        unsigned long now = 0;
        unsigned r;
        if (maux_tick(&tick) == 0)
            now = tick.ticks;
        r = (unsigned)(now ^ ((unsigned long)getpid() << 8) ^ (now >> 7));
        id = r & 0xFFFFu;
        sport = 49152u + (r % 16384u);   /* ephemeral range, never 0 */
    }
    qn = dns_build_query(argv[1], id, q, sizeof q);
    if (qn < 0) {
        fprintf(stderr, "nslookup: cannot encode %s\n", argv[1]);
        return 1;
    }

    /* Queue the query for netd (udp <server> <sport> 53 <hex>). */
    memset(&r, 0, sizeof r);
    r.kind = NETD_REQ_UDP;
    r.dst = server;
    r.sport = sport;
    r.dport = 53;
    for (i = 0; i < qn; i++)
        r.payload[i] = q[i];
    r.plen = qn;
    n = netd_req_format(&r, req, sizeof req);
    write_file(NETD_REQ_PATH, req, n);
    printf("nslookup: query for %s id=%u queued to %s (sport %u)\n", argv[1], id, argv[2] ? argv[2] : "netd dns", sport);

    /* Look for the reply in the tap log. A2-698: the host answers in real
     * time while an unthrottled emulator runs the guest clock far faster,
     * so one immediate read never saw the reply. Re-scan until a generous
     * tick deadline; the probe returns the moment it matches. */
    {
        struct maux_tickinfo t0t;
        unsigned long deadline = 0;
        if (maux_tick(&t0t) == 0)
            deadline = t0t.ticks + NSL_REPLY_WAIT_TICKS;
        for (;;) {
            int tx = 0, plen;
            n = netd_tap_read_recent(NETD_TAP_PATH, text, sizeof text);
            off = 0;
            while (n > 0) {
                plen = (int)sizeof pkt;
                if (netd_tap_next(text, n, &off, &tx, pkt, &plen) != 1)
                    break;
                {
                    dns_reply rep;
                    ip4_addr sa, da;
                    int hl;
                    if (tx)
                        continue;
                    if (plen < 28 || pkt[9] != IP4_PROTO_UDP)
                        continue;
                    hl = (int)(pkt[0] & 0x0F) * 4;
                    /* A2-667: validate the header length before indexing
                     * into the packet (a lying IHL reads past the datagram). */
                    if (hl < 20 || hl > plen - 8)
                        continue;
                    da = ((ip4_addr)pkt[16] << 24) | ((ip4_addr)pkt[17] << 16) | ((ip4_addr)pkt[18] << 8) | pkt[19];
                    sa = ((ip4_addr)pkt[12] << 24) | ((ip4_addr)pkt[13] << 16) | ((ip4_addr)pkt[14] << 8) | pkt[15];
                    if (da != conf.ip || sa != server)
                        continue;
                    if (((unsigned)pkt[hl] << 8 | pkt[hl + 1]) != 53)
                        continue;
                    if (dns_parse_reply(pkt + hl + 8, plen - hl - 8, &rep) < 0)
                        continue;
                    if (rep.id != id)
                        continue;
                    if (!ns_eq_ci(rep.qname, argv[1]))
                        continue;
                    if (rep.rcode)
                        printf("nslookup: rcode %d for %s\n", rep.rcode, argv[1]);
                    for (i = 0; i < rep.naddrs; i++) {
                        char a[16];
                        ip4_format_dotted(rep.addrs[i], a, sizeof a);
                        printf("Name: %s\nAddress: %s\n", argv[1], a);
                    }
                    if (!rep.naddrs)
                        printf("nslookup: no A records for %s\n", argv[1]);
                    return 0;
                }
            }
            if (maux_tick(&t0t) != 0)
                break;
            if (deadline && t0t.ticks >= deadline)
                break;
            if (maux_poll(0, t0t.ticks + 6) < 0 && errno != EINTR)
                break;
        }
    }
    fputs("nslookup: no reply yet (netd writes it to /var/run/netd.tap)\n", stderr);
    return 1;
}

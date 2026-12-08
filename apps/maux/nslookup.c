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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../os/maux/netd/dns_core.h"
#include "../../os/maux/netd/netd_ipc.h"

#define NS_FILE_MAX 8192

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
    unsigned id;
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

    id = 1;
    {
        struct { unsigned long t; } seed;
        seed.t = (unsigned long)id;
        id = (unsigned)((seed.t * 2654435761UL) & 0xFFFF);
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
    r.sport = 40000;
    r.dport = 53;
    for (i = 0; i < qn; i++)
        r.payload[i] = q[i];
    r.plen = qn;
    n = netd_req_format(&r, req, sizeof req);
    write_file(NETD_REQ_PATH, req, n);
    printf("nslookup: query for %s id=%u queued to %s (spool 40000)\n", argv[1], id, argv[2] ? argv[2] : "netd dns");

    /* Look for the reply in the tap log. */
    n = read_file(NETD_TAP_PATH, text, sizeof text);
    if (n > 0) {
        int tx = 0, plen = (int)sizeof pkt;
        while (netd_tap_next(text, n, &off, &tx, pkt, &plen) == 1) {
            dns_reply rep;
            ip4_addr sa, da;
            int hl;
            if (tx)
                continue;
            if (plen < 28 || pkt[9] != IP4_PROTO_UDP)
                continue;
            hl = (int)(pkt[0] & 0x0F) * 4;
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
    fputs("nslookup: no reply yet (netd writes it to /var/run/netd.tap)\n", stderr);
    return 1;
}

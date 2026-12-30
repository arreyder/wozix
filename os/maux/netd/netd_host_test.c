/* netd_host_test.c -- host unit tests for the A2-663 Batch B cores.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I os/maux/netd -I apps/maux \
 *       os/maux/netd/netd_host_test.c os/maux/netd/host_test.c... no: the
 *       cores are header-only, so only the three Batch A .c files are linked.
 *
 * Covers netd_ipc (conf/stat/req/tap), ifconfig, dns_core (compression
 * pointers and malformed bounds), a2dump_core (ICMP/UDP/TCP) and an
 * end-to-end framed ICMP ping + UDP echo + DNS pipeline over the framer.
 */
#include <stdio.h>
#include <string.h>

#include "netd_ipc.h"
/* A2-709: only ping_icmp_match() is needed here; the other static helpers in
 * ping_fmt.h would trip gcc-15 -Werror=unused-function. */
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "ping_fmt.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include "dns_core.h"
#include "nslookup_core.h"
#include "a2dump_core.h"
#include "slip_crc.h"
#include "ipv4_core.h"
#include "../../apps/maux/ifconfig_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

static void test_ipc(void)
{
    netd_conf c, c2;
    netd_stat st, st2;
    netd_req r, r2;
    char b[1024], t[512];
    ip4_addr a;
    int n;

    ip4_format_dotted(IP4_A2, b, sizeof b);
    check(ip4_parse_dotted(b, &a) && a == IP4_A2, "ipc: a valid quad parses");
    check(ip4_parse_dotted("255.255.255.0", &a) && a == 0xFFFFFF00u, "ipc: a mask parses");
    check(!ip4_parse_dotted("198.51.100.256", &a), "ipc: 256 is rejected");
    check(!ip4_parse_dotted("198.51.100", &a), "ipc: three parts are rejected");
    check(!ip4_parse_dotted("198.51.100.2.5", &a), "ipc: five parts are rejected");
    check(!ip4_parse_dotted("", &a), "ipc: empty is rejected");
    check(!ip4_parse_dotted(".1.2.3", &a), "ipc: a leading dot is rejected");
    check(!ip4_parse_dotted("1.2.3.", &a), "ipc: a trailing dot is rejected");
    check(!ip4_parse_dotted("1.2.3.x", &a), "ipc: a non-digit is rejected");
    n = ip4_format_dotted(0xC6336401u, b, sizeof b);
    check(n == 12 && strcmp(b, "198.51.100.1") == 0, "ipc: the format is exact");
    check(ip4_parse_dotted("198.51.100.1", &a) && a == 0xC6336401u,
          "ipc: an explicit RFC 5737 literal parses");

    netd_conf_default(&c);
    n = netd_conf_format(&c, b, sizeof b);
    { char needle[40], ipbuf[32]; ip4_format_dotted(IP4_A2, ipbuf, sizeof ipbuf);
      snprintf(needle, sizeof needle, "ip %s", ipbuf);
      check(n > 0 && strstr(b, needle) && strstr(b, "mtu 576"), "ipc: conf format"); }
    netd_conf_default(&c2);
    check(netd_conf_parse(b, n, &c2) == 5, "ipc: every conf key is set");
    check(c2.ip == c.ip && c2.mask == c.mask && c2.gw == c.gw && c2.dns == c.dns && c2.mtu == c.mtu,
          "ipc: the conf round trip is exact");
    netd_conf_default(&c2);
    c2.ip = 0x01010101u;
    n = netd_conf_parse("ip 198.51.100.7\nmtu 999\nweird stuff\ndns 198.51.100.6\n", 53, &c2);
    check(n == 2 && c2.ip == 0xC6336407u && c2.dns == 0xC6336406u && c2.mtu == 576,
          "ipc: a malformed MTU leaves the field alone and unknown keys are ignored");

    netd_stat_zero(&st);
    st.rx_packets = 7; st.tx_bytes = 1234; st.crc_errors = 2; st.vj_compressed = 5;
    n = netd_stat_format(&st, b, sizeof b);
    netd_stat_zero(&st2);
    check(netd_stat_parse(b, n, &st2) == 8, "ipc: stat keys parsed");
    check(st2.rx_packets == 7 && st2.tx_bytes == 1234 && st2.crc_errors == 2 &&
          st2.vj_compressed == 5, "ipc: the stat round trip is exact");

    memset(&r, 0, sizeof r);
    r.kind = NETD_REQ_PING; r.dst = IP4_PEER; r.id = 4660; r.seq = 3;
    n = netd_req_format(&r, t, sizeof t);
    { char want[64], peer[32]; ip4_format_dotted(IP4_PEER, peer, sizeof peer);
      snprintf(want, sizeof want, "ping %s 4660 3\n", peer);
      check(n > 0 && strcmp(t, want) == 0, "ipc: a ping request formats"); }
    check(netd_req_parse(t, n, &r2) == 1 && r2.kind == NETD_REQ_PING &&
          r2.id == 4660 && r2.seq == 3, "ipc: a ping request parses");
    memset(&r, 0, sizeof r);
    r.kind = NETD_REQ_UDP; r.dst = IP4_PEER; r.sport = 40000; r.dport = 53;
    r.payload[0] = 0xAB; r.payload[1] = 0x00; r.plen = 2;
    n = netd_req_format(&r, t, sizeof t);
    { char needle[64], peer[32]; ip4_format_dotted(IP4_PEER, peer, sizeof peer);
      snprintf(needle, sizeof needle, "udp %s 40000 53 ab00", peer);
      check(n > 0 && strstr(t, needle), "ipc: a udp request formats"); }
    check(netd_req_parse(t, n, &r2) == 1 && r2.dport == 53 && r2.plen == 2 && r2.payload[0] == 0xAB,
          "ipc: a udp request parses");
    check(netd_req_parse("udp 198.51.100.1 1 2 zz", (int)strlen("udp 198.51.100.1 1 2 zz"), &r2) == 0, "ipc: bad hex is rejected");
    check(netd_req_parse("ping 999.1.1.1 1 1", (int)strlen("ping 999.1.1.1 1 1"), &r2) == 0, "ipc: a bad address is rejected");
    check(netd_req_parse("nosuch 1", 8, &r2) == 0, "ipc: an unknown request is rejected");

    /* NETD_REQ_TCP (A2-715): round-trip, connect-only, malformed matrix. */
    memset(&r, 0, sizeof r);
    r.kind = NETD_REQ_TCP; r.dst = IP4_PEER; r.dport = 7;
    strcpy(r.tag, "echo42");
    r.payload[0] = 0xDE; r.payload[1] = 0xAD; r.payload[2] = 0xBE; r.plen = 3;
    n = netd_req_format(&r, t, sizeof t);
    { char needle[64], peer[32]; ip4_format_dotted(IP4_PEER, peer, sizeof peer);
      snprintf(needle, sizeof needle, "tcp %s 7 echo42 deadbe", peer);
      check(n > 0 && strstr(t, needle),
          "ipc: a tcp request formats"); }
    /* The daemon parses TCP requests with the mutable parser (its request
     * buffer is writable); the const parser stays ping/udp-only. */
    memset(&r2, 0, sizeof r2);
    check(netd_req_parse_mut(t, n, &r2) == 1 && r2.kind == NETD_REQ_TCP &&
          r2.dport == 7 && strcmp(r2.tag, "echo42") == 0 && r2.plen == 3 &&
          r2.payload[2] == 0xBE, "ipc: a tcp request parses (mut)");
    check(netd_req_parse("tcp 198.51.100.1 80 probe1", (int)strlen("tcp 198.51.100.1 80 probe1"), &r2) == 0,
          "ipc: the const parser leaves tcp lines to the daemon");
    {
        char mb[1408];
        strcpy(mb, "tcp 198.51.100.1 80 probe1");
        check(netd_req_parse_mut(mb, (int)strlen(mb), &r2) == 1 &&
              r2.kind == NETD_REQ_TCP && r2.plen == 0,
              "ipc: a tcp connect-only request parses");
        strcpy(mb, "tcp 198.51.100.1 80 bad/tag deadbeef");
        check(netd_req_parse_mut(mb, (int)strlen(mb), &r2) == 0,
              "ipc: a tcp tag with a slash is rejected");
        strcpy(mb, "tcp 198.51.100.1 80 ..x deadbeef");
        check(netd_req_parse_mut(mb, (int)strlen(mb), &r2) == 0,
              "ipc: a tcp tag with dots is rejected");
        strcpy(mb, "tcp 999.1.1.1 80 t1 aa");
        check(netd_req_parse_mut(mb, (int)strlen(mb), &r2) == 0,
              "ipc: a tcp bad address is rejected");
        strcpy(mb, "tcp 198.51.100.1 80 t1 zz");
        check(netd_req_parse_mut(mb, (int)strlen(mb), &r2) == 0,
              "ipc: a tcp bad hex payload is rejected");
        strcpy(mb, "tcp 198.51.100.1 99999 t1 aa");
        check(netd_req_parse_mut(mb, (int)strlen(mb), &r2) == 0,
              "ipc: a tcp oversize port is rejected");
        strcpy(mb, "tcp 198.51.100.1 80 toolongtag123456 aa");
        check(netd_req_parse_mut(mb, (int)strlen(mb), &r2) == 0,
              "ipc: a tcp overlong tag is rejected");
        /* A full 600-byte TX payload: line far beyond the const 512 cap. */
        {
            int hn = snprintf(mb, sizeof mb, "tcp 198.51.100.1 7 big1 ");
            int k2;
            for (k2 = 0; k2 < 600; k2++)
                hn += snprintf(mb + hn, sizeof mb - (size_t)hn, "%02x", k2 & 0xFF);
            hn += snprintf(mb + hn, sizeof mb - (size_t)hn, "\n");
            memset(&r2, 0, sizeof r2);
            check(netd_req_parse_mut(mb, hn, &r2) == 1 && r2.plen == 600 &&
                  r2.payload[599] == (600 - 1) % 256,
                  "ipc: a 600-byte tcp TX parses via the mutable parser");
        }
    }

    {
        static netd_tcp_reply rep, rep2;
        memset(&rep, 0, sizeof rep);
        rep.status = NETD_TCP_OK;
        rep.err = 0;
        rep.dlen = 4;
        rep.data[0] = 0xCA; rep.data[1] = 0xFE; rep.data[2] = 0x00; rep.data[3] = 0x11;
        strcpy(rep.tag, "echo42");
        n = netd_tcp_reply_format(&rep, b, sizeof b);
        check(n > 0 && strstr(b, "status 0") && strstr(b, "bytes 4") &&
              strstr(b, "cafe0011"), "ipc: a tcp reply formats");
        check(netd_tcp_reply_parse(b, n, &rep2) == 1 && rep2.status == 0 &&
              rep2.dlen == 4 && rep2.data[2] == 0x00,
              "ipc: a tcp reply parses");
        check(netd_tcp_reply_parse("status 1\nerrno 111\nbytes 0\ndata \n", (int)strlen("status 1\nerrno 111\nbytes 0\ndata \n"), &rep2) == 1 &&
              rep2.status == 1 && rep2.err == 111 && rep2.dlen == 0,
              "ipc: an empty tcp reply parses");
        check(netd_tcp_reply_parse("status 0\nerrno 0\nbytes 9\ndata cafe0011\n", (int)strlen("status 0\nerrno 0\nbytes 9\ndata cafe0011\n"), &rep2) == 0,
              "ipc: a tcp reply with a byte-count mismatch is rejected");
        check(netd_tcp_reply_parse("errno 0\nbytes 0\ndata \n", (int)strlen("errno 0\nbytes 0\ndata \n"), &rep2) == 0,
              "ipc: a tcp reply without status is rejected");
        check(netd_tcp_tag_ok("a_B-9") == 1 && netd_tcp_tag_ok("") == 0 &&
              netd_tcp_tag_ok("a.b") == 0, "ipc: tag validation");
    }

    {
        unsigned char pkt[8];
        int i, off = 0, tx = 0, plen = sizeof pkt;
        for (i = 0; i < 8; i++) pkt[i] = (unsigned char)(i * 17);
        n = netd_tap_line(0, pkt, 8, b, sizeof b);
        check(n > 0 && strncmp(b, "RX 00", 5) == 0, "ipc: a tap line is tagged");
        check(netd_tap_next(b, n, &off, &tx, pkt, &plen) == 1 && plen == 8 && tx == 0 &&
              pkt[7] == 119, "ipc: a tap line round-trips");
    }
}

static void test_ifconfig(void)
{
    netd_conf c;
    netd_stat st;
    char b[512], *argv[6];
    int n;

    netd_conf_default(&c);
    argv[0] = (char *)"sl0"; argv[1] = (char *)"198.51.100.9"; argv[2] = (char *)"netmask";
    argv[3] = (char *)"255.0.0.0"; argv[4] = (char *)"mtu"; argv[5] = (char *)"240";
    check(ifc_apply(&c, 6, argv) == 0, "ifconfig: a full set applies");
    check(c.ip == 0xC6336409u && c.mask == 0xFF000000u && c.mtu == 240, "ifconfig: values applied");
    argv[1] = (char *)"198.51.100.300";
    check(ifc_apply(&c, 2, argv) == 2, "ifconfig: a bad address is refused");
    argv[1] = (char *)"198.51.100.9"; argv[2] = (char *)"mtu"; argv[3] = (char *)"999";
    check(ifc_apply(&c, 4, argv) == 2, "ifconfig: an out-of-range MTU is refused");
    argv[2] = (char *)"nosuch";
    check(ifc_apply(&c, 4, argv) == 1, "ifconfig: an unknown keyword is not recognised");

    netd_stat_zero(&st);
    check(ifc_vjhc_pct(&st) == 0, "ifconfig: no VJHC traffic is 0%");
    st.vj_compressed = 6; st.vj_uncompressed = 2;
    check(ifc_vjhc_pct(&st) == 75, "ifconfig: 6 of 8 compressed is 75%");
    netd_conf_default(&c);
    st.rx_packets = 1; st.tx_packets = 2; st.crc_errors = 3;
    n = ifc_format(&c, &st, NETD_TAP_PATH, 0, b, sizeof b);
    { char ipbuf[32], needle[48]; ip4_format_dotted(c.ip, ipbuf, sizeof ipbuf);
      snprintf(needle, sizeof needle, "inet %s", ipbuf);
      check(n > 0 && strstr(b, "sl0") && strstr(b, needle) &&
            strstr(b, "netmask 255.255.255.0") && strstr(b, "mtu 576"), "ifconfig: the display"); }
    check(strstr(b, "CRC errors 3") && strstr(b, "tap off"), "ifconfig: counters and tap state");
    n = ifc_format(&c, &st, NETD_TAP_PATH, 1, b, sizeof b);
    check(n > 0 && strstr(b, "tap on") && strstr(b, NETD_TAP_PATH), "ifconfig: the tap path is shown");
}

static void test_dns(void)
{
    unsigned char q[256], rep[256];
    dns_reply r;
    char name[DNS_MAX_NAME];
    int n, next;

    n = dns_encode_name("example.com", q, sizeof q);
    check(n == 13 && q[0] == 7 && memcmp(q + 1, "example", 7) == 0 && q[8] == 3, "dns: a name encodes");
    check(dns_encode_name("", q, sizeof q) < 0, "dns: an empty name is refused");
    check(dns_encode_name("a..b", q, sizeof q) < 0, "dns: an empty label is refused");
    check(dns_encode_name(".leading", q, sizeof q) < 0, "dns: a leading dot is refused");
    check(dns_encode_name("trailing.", q, sizeof q) < 0, "dns: a trailing dot is refused");
    {
        char longl[80];
        memset(longl, 'a', 64); longl[64] = '\0';
        check(dns_encode_name(longl, q, sizeof q) < 0, "dns: a 64-byte label is refused");
    }
    n = dns_build_query("a.bc", 0x1234, q, sizeof q);
    check(n == 12 + 6 + 4, "dns: the query length is right");
    check(q[0] == 0x12 && q[1] == 0x34 && q[2] == 0x01 && q[5] == 1, "dns: header id and RD/QD");
    check(q[n - 4] == 0 && q[n - 3] == 1 && q[n - 2] == 0 && q[n - 1] == 1, "dns: QTYPE A / QCLASS IN");

    /* a synthetic reply: header, one question (pointing back with 0xC0), one
     * A answer whose name is also a compression pointer. */
    memset(rep, 0, sizeof rep);
    n = dns_build_query("a.bc", 0x1234, rep, sizeof rep);
    rep[2] = 0x81; rep[3] = 0x80;        /* QR=1, RD=1, RA=1, rcode=0 */
    rep[6] = 0; rep[7] = 1;              /* ANCOUNT = 1 */
    rep[n + 0] = 0xC0; rep[n + 1] = 0x0C; /* A record name -> the question name */
    rep[n + 2] = 0; rep[n + 3] = 1;      /* TYPE A */
    rep[n + 4] = 0; rep[n + 5] = 1;      /* CLASS IN */
    rep[n + 6] = 0; rep[n + 7] = 0; rep[n + 8] = 0; rep[n + 9] = 60;
    rep[n + 10] = 0; rep[n + 11] = 4;    /* RDLENGTH 4 */
    rep[n + 12] = 198; rep[n + 13] = 51; rep[n + 14] = 100; rep[n + 15] = 5;
    check(dns_parse_reply(rep, n + 16, &r) == 0, "dns: a reply with pointers parses");
    check(r.id == 0x1234 && r.ancount == 1 && r.rcode == 0, "dns: id/ancount/rcode");
    check(r.naddrs == 1 && r.addrs[0] == 0xC6336405u, "dns: the A record address");
    check(strcmp(r.qname, "a.bc") == 0, "dns: the question name was decompressed");
    rep[3] = 3;                          /* NXDOMAIN */
    check(dns_parse_reply(rep, n + 16, &r) == 0 && r.rcode == 3, "dns: a nonzero rcode is reported");
    rep[3] = 0;
    check(dns_parse_reply(rep, 10, &r) < 0, "dns: a short message is refused");
    rep[n + 0] = 0xC0; rep[n + 1] = (unsigned char)(n + 0);   /* points at itself */
    check(dns_parse_reply(rep, n + 16, &r) < 0, "dns: a self-referential pointer is refused");
    rep[n + 0] = 0xC0; rep[n + 1] = 0xFF;                     /* beyond the message */
    check(dns_parse_reply(rep, n + 16, &r) < 0, "dns: an out-of-range pointer is refused");
    rep[n + 0] = 0xC0; rep[n + 1] = 0x0C;
    rep[2] = 0x01;                       /* QR = 0: not a reply */
    check(dns_parse_reply(rep, n + 16, &r) < 0, "dns: a query is not a reply");
    check(dns_read_name((const unsigned char *)"", 0, 0, name, sizeof name, &next) < 0,
          "dns: a name at the end of the buffer is refused");
}

static void test_a2dump(void)
{
    unsigned char pkt[128];
    char line[128];
    int n, i;

    for (i = 0; i < 128; i++) pkt[i] = 0;
    pkt[0] = 0x45; pkt[9] = IP4_PROTO_ICMP;
    pkt[12] = 198; pkt[13] = 51; pkt[14] = 100; pkt[15] = 1;
    pkt[16] = 198; pkt[17] = 51; pkt[18] = 100; pkt[19] = 2;
    pkt[20] = IP4_ICMP_ECHO; pkt[21] = 0;
    pkt[24] = 0x12; pkt[25] = 0x34; pkt[26] = 0; pkt[27] = 3;
    n = a2dump_format(pkt, 28, line, sizeof line);
    check(n > 0 && strcmp(line, "IP 198.51.100.1 > 198.51.100.2 icmp echo request id=4660 seq=3 len=8") == 0,
          "a2dump: an echo request line");
    pkt[20] = IP4_ICMP_ECHO_REPLY;
    n = a2dump_format(pkt, 28, line, sizeof line);
    check(n > 0 && strstr(line, "icmp echo reply"), "a2dump: an echo reply line");

    pkt[9] = IP4_PROTO_UDP;
    pkt[20] = 0; pkt[21] = 53; pkt[22] = 0x9C; pkt[23] = 0x40;
    n = a2dump_format(pkt, 28, line, sizeof line);
    check(n > 0 && strcmp(line, "IP 198.51.100.1 > 198.51.100.2 udp 53 > 40000 len=8") == 0,
          "a2dump: a udp line");

    pkt[9] = IP4_PROTO_TCP;
    pkt[20] = 0x9C; pkt[21] = 0x40; pkt[22] = 0; pkt[23] = 23;
    pkt[24] = 0; pkt[25] = 0; pkt[26] = 0x01; pkt[27] = 0x00;
    pkt[28] = 0; pkt[29] = 0; pkt[30] = 0x02; pkt[31] = 0x00;
    pkt[32] = 0x50; pkt[33] = 0x18;
    n = a2dump_format(pkt, 40, line, sizeof line);
    check(n > 0 && strcmp(line, "IP 198.51.100.1 > 198.51.100.2 tcp 40000 > 23 [ACK,PSH] seq=256 ack=512 len=0") == 0,
          "a2dump: a tcp line with flags");
    pkt[33] = 0x02;
    n = a2dump_format(pkt, 40, line, sizeof line);
    check(n > 0 && strstr(line, "[SYN]"), "a2dump: the SYN flag");
    pkt[33] = 0x00;
    n = a2dump_format(pkt, 40, line, sizeof line);
    check(n > 0 && strstr(line, "[none]"), "a2dump: no flags");

    pkt[9] = 47;
    n = a2dump_format(pkt, 40, line, sizeof line);
    check(n > 0 && strstr(line, "proto 47"), "a2dump: an unknown protocol");
    pkt[0] = 0x65;
    n = a2dump_format(pkt, 40, line, sizeof line);
    check(n > 0 && strstr(line, "malformed"), "a2dump: a non-IPv4 packet is flagged");
    pkt[0] = 0x45;
    n = a2dump_format(pkt, 10, line, sizeof line);
    check(n > 0 && strstr(line, "malformed"), "a2dump: a short packet is flagged");
}

/* End to end over the framer: an ICMP ping, a UDP echo and a DNS query arrive
 * as framed bytes, are decompressed/dispatched by the same code netd runs, and
 * the reply (if any) is framed again for the peer. */
static void test_e2e(void)
{
    ip4_core ip;
    unsigned char dat[600], fr[700];
    unsigned char reply[600];
    unsigned char icmp_payload[8];
    slip_rx rx;
    int n, frn, i, rc, blen = 0, replylen;

    ip4_init(&ip, IP4_A2, 0xFFFFFF00u, IP4_PEER, 576);
    for (i = 0; i < 8; i++)
        icmp_payload[i] = (unsigned char)('A' + i);

    /* --- inbound ICMP echo request, framed --- */
    n = ip4_build(&ip, IP4_PEER, IP4_A2, IP4_PROTO_ICMP, 16, 0, 64, dat, sizeof dat);
    dat[20] = IP4_ICMP_ECHO; dat[21] = 0;
    dat[22] = 0; dat[23] = 0;
    dat[24] = 0xBE; dat[25] = 0xEF; dat[26] = 0; dat[27] = 9;
    for (i = 0; i < 8; i++)
        dat[28 + i] = icmp_payload[i];
    { unsigned short ck = ip_checksum(dat + 20, 16); dat[22] = (unsigned char)(ck >> 8); dat[23] = (unsigned char)ck; }
    frn = slip_encode(SLIP_T_IPV4, dat, 20 + 16, fr, sizeof fr);
    check(frn > 0, "e2e: the ping frame encodes");
    slip_rx_init(&rx);
    rc = 0;
    for (i = 0; i < frn; i++) {
        int r = slip_rx_byte(&rx, fr[i]);
        if (r == 1) {
            rc = 1;
            blen = slip_rx_payload_len(&rx);
            memcpy(dat, slip_rx_payload(&rx), (size_t)blen);
        }
    }
    check(rc == 1 && rx.type == SLIP_T_IPV4 && blen == 36, "e2e: the ping frame decodes");
    replylen = ip4_handle(&ip, dat, blen, reply, sizeof reply);
    check(replylen == 36, "e2e: the daemon answers the ping");
    check(reply[20] == IP4_ICMP_ECHO_REPLY && memcmp(reply + 28, icmp_payload, 8) == 0,
          "e2e: the reply echoes the payload");
    n = slip_encode(SLIP_T_IPV4, reply, replylen, fr, sizeof fr);
    check(n > 0, "e2e: the reply frames");
    check(ip.tx == 1 && ip.icmp_tx == 1, "e2e: the daemon counted the reply");

    /* --- inbound UDP echo on port 7 --- */
    n = ip4_send_udp(&ip, IP4_A2, 1234, IP4_UDP_ECHO, icmp_payload, 8, dat, sizeof dat);
    replylen = ip4_handle(&ip, dat, n, reply, sizeof reply);
    check(replylen == n, "e2e: the daemon answers the UDP echo");
    check(((unsigned)reply[20] << 8 | reply[21]) == IP4_UDP_ECHO &&
          ((unsigned)reply[22] << 8 | reply[23]) == 1234, "e2e: the UDP ports are swapped");
    n = slip_encode(SLIP_T_IPV4, reply, replylen, fr, sizeof fr);
    check(n > 0, "e2e: the UDP reply frames");

    /* --- inbound DNS query: delivered, deliberately not answered --- */
    {
        unsigned char q[512];
        int qn = dns_build_query("example.com", 0x4242, q, sizeof q);
        unsigned long before = ip.udp_rx;
        n = ip4_send_udp(&ip, IP4_A2, 40000, IP4_UDP_DNS, q, qn, dat, sizeof dat);
        frn = slip_encode(SLIP_T_IPV4, dat, n, fr, sizeof fr);
        check(frn > 0, "e2e: the DNS query frames");
        replylen = ip4_handle(&ip, dat, n, reply, sizeof reply);
        check(replylen == 0 && ip.udp_rx == before + 1,
              "e2e: the DNS query is received and not answered");
    }

    /* --- the tap line round trip the tools use --- */
    {
        char line[512], all[1024];
        unsigned char out[600];
        int off = 0, tx = 0, plen = (int)sizeof out;
        n = netd_tap_line(0, dat, 28, line, sizeof line);
        snprintf(all, sizeof all, "%s", line);
        check(netd_tap_next(all, (int)strlen(all), &off, &tx, out, &plen) == 1 &&
              plen == 28 && out[9] == IP4_PROTO_UDP, "e2e: the tap line carries a datagram");
    }
}


/* A2-698: the tools' tap readers must see the newest record even when the
 * bounded tap is far larger than their scan buffer, and the A2-695 ICMP
 * reply must match through netd_tap_next + ping_icmp_match. */
static void test_tap_recent(void)
{
    const char *path = "/tmp/a2698-netd-tap-test.tap";
    char buf[4096], line[256];
    unsigned char pkt[600], filler[40], reply[28];
    int i, fd, off, tx, plen, n, nf = 0;

    for (i = 0; i < 40; i++)
        filler[i] = (unsigned char)(0x10 + i);
    memset(reply, 0, sizeof reply);
    reply[0] = 0x45; reply[2] = 0; reply[3] = 28;
    reply[9] = 1;                                  /* ICMP */
    reply[12] = 10; reply[13] = 77; reply[14] = 0; reply[15] = 1;   /* src */
    reply[16] = 10; reply[17] = 77; reply[18] = 0; reply[19] = 2;   /* dst */
    reply[20] = 0;                                 /* echo reply */
    reply[24] = 0x26; reply[25] = 0x8F;            /* id 9871 */
    reply[26] = 0; reply[27] = 1;                  /* seq 1 */

    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    check(fd >= 0, "tap: scratch file opens");
    if (fd >= 0) {
        /* 120 filler TX lines (~85 B each) overflow a 4 KiB scan buffer;
         * the interesting RX reply is written LAST. */
        for (i = 0; i < 120; i++) {
            n = netd_tap_line(1, filler, sizeof filler, line, sizeof line);
            if (n <= 0)
                break;
            if (write(fd, line, (unsigned)n) != n)
                break;
        }
        n = netd_tap_line(0, reply, sizeof reply, line, sizeof line);
        if (n > 0 && write(fd, line, (unsigned)n) != n)
            n = 0;
        close(fd);

        n = netd_tap_read_recent(path, buf, sizeof buf);
        check(n > 0 && strstr(buf, "RX ") != NULL,
              "tap: the recent reader keeps the newest RX record");
        off = 0;
        for (;;) {
            plen = (int)sizeof pkt;
            if (netd_tap_next(buf, n, &off, &tx, pkt, &plen) != 1)
                break;
            if (tx)
                continue;
            if (ping_icmp_match(pkt, plen, 9871, 1)) {
                nf = 1;
                break;
            }
        }
        check(nf, "tap: ping_icmp_match finds the A2-695 reply in the tail");
        remove(path);
    }
}

/* A2-709: the exact DNS reply record the host puts on the wire must match
 * through netd_tap_line -> netd_tap_read_recent -> netd_tap_next ->
 * nslookup_udp_reply; pins the parse the guest needs. */
static void test_nslookup_tap(void)
{
    const char *path = "/tmp/a2709-nslookup-tap-test.tap";
    unsigned char pkt[128], dec[128];
    char buf[1024], line[512];
    dns_reply r;
    int fd, n, off = 0, tx = 0, plen = 0, nl, ok = 0;

    memset(pkt, 0, sizeof pkt);
    memset(dec, 0, sizeof dec);
    /* IPv4: 198.51.100.1 -> 198.51.100.2, UDP, 20 + 8 + 43 = 71 bytes. */
    pkt[0] = 0x45;
    pkt[2] = 0; pkt[3] = 71;
    pkt[8] = 64; pkt[9] = 17;
    pkt[12] = 198; pkt[13] = 51; pkt[14] = 100; pkt[15] = 1;
    pkt[16] = 198; pkt[17] = 51; pkt[18] = 100; pkt[19] = 2;
    /* UDP: sport 53 -> dport 55970, len 51. */
    pkt[20] = 0; pkt[21] = 53;
    pkt[22] = 0xDA; pkt[23] = 0xA2;
    pkt[24] = 0; pkt[25] = 51;
    /* DNS reply: id 0x1234, QR+RD+RA, qd=1 an=1. */
    pkt[28] = 0x12; pkt[29] = 0x34;
    pkt[30] = 0x81; pkt[31] = 0x80;
    pkt[32] = 0; pkt[33] = 1;
    pkt[34] = 0; pkt[35] = 1;
    /* Question: localhost A IN. */
    pkt[40] = 9;
    memcpy(pkt + 41, "localhost", 9);
    pkt[50] = 0;
    pkt[51] = 0; pkt[52] = 1;
    pkt[53] = 0; pkt[54] = 1;
    /* Answer: name ptr, A IN, ttl 300, 127.0.0.1. */
    pkt[55] = 0xC0; pkt[56] = 0x0C;
    pkt[57] = 0; pkt[58] = 1;
    pkt[59] = 0; pkt[60] = 1;
    pkt[61] = 0; pkt[62] = 0; pkt[63] = 1; pkt[64] = 0x2C;
    pkt[65] = 0; pkt[66] = 4;
    pkt[67] = 127; pkt[68] = 0; pkt[69] = 0; pkt[70] = 1;

    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    check(fd >= 0, "nslookup: scratch tap opens");
    if (fd < 0)
        return;
    nl = netd_tap_line(0, pkt, 71, line, sizeof line);
    check(nl > 0 && strncmp(line, "RX ", 3) == 0, "nslookup: the reply records as RX");
    if (nl > 0)
        check(write(fd, line, (unsigned)nl) == nl, "nslookup: record written");
    close(fd);

    n = netd_tap_read_recent(path, buf, sizeof buf);
    off = 0;
    while (n > 0 && netd_tap_next(buf, n, &off, &tx, dec, &plen) == 1) {
        if (tx)
            continue;
        if (nslookup_udp_reply(dec, plen, 0xC6336402UL, 0xC6336401UL, &r)) {
            ok = 1;
            break;
        }
    }
    check(ok, "nslookup: the exact RX record matches through netd_tap_next");
    check(ok && r.id == 0x1234, "nslookup: reply id decodes");
    check(ok && strcmp(r.qname, "localhost") == 0, "nslookup: qname decodes");
    check(ok && r.naddrs == 1 && r.addrs[0] == 0x7F000001UL, "nslookup: A record decodes");
    check(ok && !nslookup_udp_reply(dec, plen, 0xC6336402UL, 0xC6336409UL, &r),
          "nslookup: a reply from another server is rejected");
    remove(path);
}

/* A2-922: the fds SYS_POLL can wait on. The pppnetd bug this guards was
 * `if (dev_fd < 8) return 0;`: every fd open() hands back (3..7) was refused. */
static void test_fd_pollable(void)
{
    int fd;
    for (fd = 0; fd <= 7; fd++)
        check(netd_fd_pollable(fd), "netd_fd_pollable: fd 0..7 can be polled");
    check(netd_fd_pollable(3) && netd_fd_pollable(7),
          "netd_fd_pollable: the fds open() returns for a device (3..7)");
    check(!netd_fd_pollable(-1), "netd_fd_pollable: -1 (open failed) cannot");
    check(!netd_fd_pollable(8) && !netd_fd_pollable(9) && !netd_fd_pollable(255),
          "netd_fd_pollable: 8 and up do not fit SYS_POLL's one-byte mask");
}

/* A2-924: netd_tcp_reply_parse used to copy the "data" field into a 4,112-byte
 * static before decoding it; it now decodes in place. These pin the behaviour
 * the copy provided: the field cap, the NUL stop, and the fields after "data". */
static void test_reply_parse_in_place(void)
{
    static netd_tcp_reply rep;
    static char big[NETD_TCP_RX_MAX * 2 + 256];
    unsigned char o[8];
    int i, n;

    check(netd_hex_decode_n("cafe0011", 8, o, 8) == 4 && o[0] == 0xCA && o[3] == 0x11,
          "hex_decode_n: a whole field");
    check(netd_hex_decode_n("cafe0011", 4, o, 8) == 2 && o[1] == 0xFE,
          "hex_decode_n: only `len` characters are read");
    check(netd_hex_decode_n("cafe0011", 3, o, 8) == -1,
          "hex_decode_n: a cut in the middle of a byte is odd, so rejected");
    check(netd_hex_decode_n("ca\0fe", 6, o, 8) == 1,
          "hex_decode_n: stops at a NUL like the terminated copy did");
    check(netd_hex_decode_n(" ca fe\r\n", 9, o, 8) == 2,
          "hex_decode_n: blanks are skipped");
    check(netd_hex_decode_n("cafe0011", 8, o, 3) == -1,
          "hex_decode_n: more bytes than the cap is rejected");
    check(netd_hex_decode_n("zz", 2, o, 8) == -1, "hex_decode_n: a non-hex digit is rejected");
    check(netd_hex_decode("cafe", o, 8) == 2, "hex_decode: the NUL-terminated form still works");

    /* The largest legal reply: 2,048 bytes = 4,096 hex characters. */
    memset(&rep, 0, sizeof rep);
    rep.dlen = NETD_TCP_RX_MAX;
    for (i = 0; i < NETD_TCP_RX_MAX; i++)
        rep.data[i] = (unsigned char)(i * 7 + 3);
    {
        static netd_tcp_reply back;
        n = netd_tcp_reply_format(&rep, big, (int)sizeof big);
        check(n > 4096 && netd_tcp_reply_parse(big, n, &back) == 1 && back.dlen == NETD_TCP_RX_MAX &&
              memcmp(back.data, rep.data, NETD_TCP_RX_MAX) == 0,
              "reply parse: a full 2,048-byte reply decodes in place");
    }
    /* A data field past the cap the copy had (4,111 characters) was cut there,
     * left an odd count and was refused. It still is. */
    {
        int k = snprintf(big, sizeof big, "status 0\nerrno 0\nbytes 2100\ndata ");
        for (i = 0; i < 2100; i++)
            k += snprintf(big + k, sizeof big - (size_t)k, "%02x", i & 0xFF);
        k += snprintf(big + k, sizeof big - (size_t)k, "\n");
        check(k > 4200 && netd_tcp_reply_parse(big, k, &rep) == 0,
              "reply parse: a data field past the 4,111-character cap is refused");
    }
    /* Lines after "data" still parse (the field is no longer copied out). */
    {
        const char *t = "status 0\nbytes 2\ndata cafe\nerrno 111\n";
        check(netd_tcp_reply_parse(t, (int)strlen(t), &rep) == 1 && rep.dlen == 2 &&
              rep.err == 111 && rep.data[0] == 0xCA && rep.data[1] == 0xFE,
              "reply parse: the lines after data are still read");
        t = "status 0\nbytes 2\ndata ca";
        check(netd_tcp_reply_parse(t, (int)strlen(t), &rep) == 0,
              "reply parse: a data field cut short is refused");
        t = "status 0\nbytes 2\ndata cafe";
        check(netd_tcp_reply_parse(t, (int)strlen(t), &rep) == 1 && rep.dlen == 2,
              "reply parse: the last line needs no newline");
    }
}

int main(void)
{
    test_fd_pollable();
    test_reply_parse_in_place();
    test_ipc();
    test_ifconfig();
    test_dns();
    test_a2dump();
    test_e2e();
    test_tap_recent();
    test_nslookup_tap();
    printf("ip_serial_tools: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

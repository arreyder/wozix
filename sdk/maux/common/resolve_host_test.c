/* Host unit tests for the shared resolver core (A2-1374; pure C, no SDK).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -D_POSIX_C_SOURCE=200809L \
 *       -o build/resolve_core_host_test sdk/maux/common/resolve_host_test.c
 *   ./build/resolve_core_host_test
 *
 * Covers /etc/hosts matching, /etc/resolv.conf parsing and search candidates,
 * the RFC 1035 query/reply wire codec (compression pointers, bounds, NXDOMAIN,
 * truncation, malformed packets) and the small text helpers.
 */
#include <stdio.h>
#include <string.h>

#include "../include/resolve_core.h"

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

static int L(const char *s)
{
    return (int)strlen(s);
}

static void test_hosts(void)
{
    char out[RC_OUT_BYTES];
    int n;

    n = rc_hosts_lookup("127.0.0.1 localhost\n", 20, "localhost", out, sizeof out);
    check(n == 1 && strcmp(out, "127.0.0.1") == 0, "hosts: one line, one name");

    n = rc_hosts_lookup("203.0.113.5 lab1 lab-host apple2e\n", 30, "lab-host", out, sizeof out);
    check(n == 1 && strcmp(out, "203.0.113.5") == 0, "hosts: several names per line");

    n = rc_hosts_lookup("127.0.0.1 lab.local\n", 21, "LAB.LOCAL", out, sizeof out);
    check(n == 1, "hosts: names match case-insensitively");

    n = rc_hosts_lookup("# a comment\n127.0.0.1 loop # trailing\n", 38, "loop", out, sizeof out);
    check(n == 1 && strcmp(out, "127.0.0.1") == 0, "hosts: comments skipped, trailing ignored");

    n = rc_hosts_lookup("127.0.0.1 localhost\n", 20, "nowhere.invalid", out, sizeof out);
    check(n == 0, "hosts: an absent name returns 0");

    n = rc_hosts_lookup("\r\n127.0.0.1\tlab.local\r\n\r\n", 26, "lab.local", out, sizeof out);
    check(n == 1 && strcmp(out, "127.0.0.1") == 0, "hosts: blank lines and CRLF tolerated");

    n = rc_hosts_lookup("127.0.0.1 a\n203.0.113.2 a\n", 24, "a", out, sizeof out);
    check(n == 2 && strcmp(out, "127.0.0.1") == 0 &&
          strcmp(out + 10, "203.0.113.2") == 0, "hosts: two lines, two addresses in order");

    n = rc_hosts_lookup("127.0.0.1 lab1\n", 16, "lab", out, sizeof out);
    check(n == 0, "hosts: a name must match a whole field");

    n = rc_hosts_lookup("", 0, "anything", out, sizeof out);
    check(n == 0, "hosts: empty text");

    n = rc_hosts_lookup("# only a comment\n", 17, "x", out, sizeof out);
    check(n == 0, "hosts: comment-only text");

    n = rc_hosts_lookup("127.0.0.1 a\n203.0.113.2 a\n203.0.113.3 a\n", 37, "a", out, sizeof out);
    check(n == 3, "hosts: three matching lines");

    {
        /* RC_MAX_ADDRS (8) is the list cap: the ninth line is not stored but
         * the scan keeps going and stays bounded. */
        static const char many[] =
            "1.0.0.1 x\n1.0.0.2 x\n1.0.0.3 x\n1.0.0.4 x\n"
            "1.0.0.5 x\n1.0.0.6 x\n1.0.0.7 x\n1.0.0.8 x\n1.0.0.9 x\n";
        n = rc_hosts_lookup(many, (unsigned)sizeof many - 1u, "x", out, sizeof out);
        check(n == RC_MAX_ADDRS, "hosts: address list capped at RC_MAX_ADDRS");
        check(n == 8 && strcmp(out + 8 * (RC_MAX_ADDRS - 1), "1.0.0.8") == 0,
              "hosts: the cap keeps the first addresses");
    }

    n = rc_hosts_lookup("1.2.3.4 x\n", 10, "x", out, 4);
    check(n == 0, "hosts: an output cap too small stores nothing");

    {
        static const char over[] = "1234567890123456789012345678901234567890"
            "1234567890123456789012345 x\n";
        n = rc_hosts_lookup(over, (unsigned)sizeof over - 1u, "x", out, sizeof out);
        check(n == 0, "hosts: an address longer than an address slot is dropped");
    }

    {
        ip4_addr a;
        check(rc_hosts_first("127.0.0.1 localhost\n", 20, "localhost", &a) == 0 &&
              a == 0x7F000001u, "hosts_first: the first address is parsed");
        check(rc_hosts_first("127.0.0.1 localhost\n", 20, "absent", &a) == -1,
              "hosts_first: an absent name fails");
        check(rc_hosts_first("not-an-ip localhost\n", 19, "localhost", &a) == -1,
              "hosts_first: a non-address token fails");
    }
}

static void test_reply_split(void)
{
    char out[RC_OUT_BYTES];
    char longtok[80];
    int n;

    n = rc_addrs_split("1.2.3.4\0", 8, out, sizeof out);
    check(n == 1 && strcmp(out, "1.2.3.4") == 0,
          "reply: one entry with a trailing NUL");

    n = rc_addrs_split("\0\0", 2, out, sizeof out);
    check(n == 0, "reply: empty runs are dropped");

    n = rc_addrs_split("1.2.3.4", 7, out, sizeof out);
    check(n == 1 && strcmp(out, "1.2.3.4") == 0,
          "reply: a final entry without a trailing NUL is accepted");

    n = rc_addrs_split("1.1.1.1\0\0\1.0.0.1\0", 14, out, sizeof out);
    check(n == 2, "reply: a doubled separator does not add an entry");

    memset(longtok, 'a', sizeof longtok - 1);
    longtok[sizeof longtok - 1] = '\0';
    n = rc_addrs_split(longtok, (unsigned)strlen(longtok) + 1u, out, sizeof out);
    check(n == 0, "reply: an over-long token is dropped");

    n = rc_addrs_split("1.2.3.4\0", 8, out, 4);
    check(n == 0, "reply: a cap that cannot hold the entry stores nothing");
}

static void test_resolv(void)
{
    rc_resolv r;
    const char *s;

    s = "nameserver 192.0.2.1\n";
    check(rc_resolv_parse(s, L(s), &r) == 1 && r.has_ns &&
          r.ns == 0xC0000201u, "resolv: one nameserver");

    s = "nameserver 192.0.2.1\nnameserver 203.0.113.1\nnameserver 1.1.1.1\nnameserver 8.8.8.8\n";
    check(rc_resolv_parse(s, L(s), &r) == 1 && r.has_ns && r.ns == 0xC0000201u,
          "resolv: only the first nameserver is kept");

    s = "nameserver 300.1.1.1\nnameserver 203.0.113.1\n";
    check(rc_resolv_parse(s, L(s), &r) == 1 && r.has_ns &&
          r.ns == 0x0A000001u, "resolv: an invalid nameserver is skipped");

    s = "search a.com b.org\n";
    check(rc_resolv_parse(s, L(s), &r) == 0 && r.nsearch == 2 &&
          strcmp(r.search[0], "a.com") == 0 && strcmp(r.search[1], "b.org") == 0,
          "resolv: search keeps the domains");

    s = "# comment\n\nnameserver\t203.0.113.1 # trailing\n";
    check(rc_resolv_parse(s, L(s), &r) == 1 && r.ns == 0x0A000001u,
          "resolv: comments, tabs and blank lines");

    s = "domain b.com\nsearch a.com\n";
    check(rc_resolv_parse(s, L(s), &r) == 0 && r.nsearch == 1 &&
          strcmp(r.search[0], "a.com") == 0, "resolv: a `domain` line is ignored (search only)");

    s = "search a.com b.com c.com d.com e.com\n";
    check(rc_resolv_parse(s, L(s), &r) == 0 && r.nsearch == RC_SEARCH_MAX,
          "resolv: search domains capped at RC_SEARCH_MAX");

    s = "nameserver 203.0.113.1\r\n";
    check(rc_resolv_parse(s, L(s), &r) == 1 && r.has_ns, "resolv: CRLF nameserver line");

    s = "nameserver 1.1.1.1";
    check(rc_resolv_parse(s, L(s), &r) == 1 && r.has_ns, "resolv: missing trailing newline");

    s = "options rotate\nnameserver 2.2.2.2\n";
    check(rc_resolv_parse(s, L(s), &r) == 1 && r.ns == 0x02020202u,
          "resolv: unknown directives are ignored");

    {
        static const char big[] =
            "search 0123456789012345678901234567890123456789012345678901234567890123456789 ok.com\n";
        check(rc_resolv_parse(big, (int)sizeof big - 1, &r) == 0 && r.nsearch == 1 &&
              strcmp(r.search[0], "ok.com") == 0,
              "resolv: an over-long search token is skipped, not copied");
    }
}

static void test_candidates(void)
{
    rc_resolv r;
    char name[RC_NAME_MAX];
    const char *s = "search a.com b.org\n";

    rc_resolv_parse(s, L(s), &r);
    check(rc_candidates("host", &r) == 3, "candidates: bare name, two search domains");
    check(rc_candidates("host.x", &r) == 1, "candidates: a dotted name is used as-is");
    check(rc_candidate("host", &r, 0, name, sizeof name) == L("host.a.com") &&
          strcmp(name, "host.a.com") == 0, "candidate 0 is name.search[0]");
    check(rc_candidate("host", &r, 1, name, sizeof name) == L("host.b.org") &&
          strcmp(name, "host.b.org") == 0, "candidate 1 is name.search[1]");
    check(rc_candidate("host", &r, 2, name, sizeof name) == 4 &&
          strcmp(name, "host") == 0, "the last candidate is the bare name");
    check(rc_candidate("host", &r, 3, name, sizeof name) == -1,
          "an out-of-range candidate fails");
    check(rc_candidate("host", &r, 0, name, 5) == -1, "a too-small candidate buffer fails");

    {
        rc_resolv none;
        rc_resolv_parse("", 0, &none);
        check(rc_candidates("host", &none) == 1, "candidates: no search list means as-is");
    }
}

static void test_dns_encode(void)
{
    unsigned char out[64];
    int n;

    n = dns_encode_name("a.b", out, sizeof out);
    check(n == 5 && out[0] == 1 && out[1] == 'a' && out[2] == 1 &&
          out[3] == 'b' && out[4] == 0, "dns: two labels encode");

    n = dns_encode_name("example.com", out, sizeof out);
    check(n == 13 && out[0] == 7 && memcmp(out + 1, "example", 7) == 0 &&
          out[8] == 3 && memcmp(out + 9, "com", 3) == 0 && out[12] == 0,
          "dns: example.com encodes exactly");

    check(dns_encode_name("", out, sizeof out) == -1, "dns: empty name rejected");
    check(dns_encode_name(".", out, sizeof out) == -1, "dns: leading dot rejected");
    check(dns_encode_name("a..b", out, sizeof out) == -1, "dns: empty label rejected");
    check(dns_encode_name("a.", out, sizeof out) == -1, "dns: trailing dot rejected");
    check(dns_encode_name("0123456789012345678901234567890123456789012345678901234567890123",
                          out, sizeof out) == -1, "dns: a 64-byte label rejected");

    {
        char big[300];
        int i;
        for (i = 0; i < 4; i++) {
            memset(big + i * 64, 'a' + i, 63);
            big[i * 64 + 63] = '.';
        }
        strcpy(big + 4 * 64, "end");
        check(dns_encode_name(big, out, sizeof out) == -1,
              "dns: a name over 253 bytes rejected");
    }
}

static void test_dns_build_query(void)
{
    unsigned char q[64];
    int n = dns_build_query("example.com", 0x1234, q, sizeof q);

    check(n == 29, "query: example.com is 29 bytes");
    check(n == 29 && q[0] == 0x12 && q[1] == 0x34, "query: the id is network order");
    check(n == 29 && q[2] == 0x01 && q[3] == 0x00, "query: RD set, no other flags");
    check(n == 29 && q[4] == 0 && q[5] == 1 && q[6] == 0 && q[7] == 0 &&
          q[8] == 0 && q[9] == 0 && q[10] == 0 && q[11] == 0,
          "query: QDCOUNT 1, AN/NS/AR 0");
    check(n == 29 && q[12] == 7 && memcmp(q + 13, "example", 7) == 0, "query: label bytes");
    check(n == 29 && q[25] == 0 && q[26] == 1 && q[27] == 0 && q[28] == 1,
          "query: QTYPE A, QCLASS IN");
    check(dns_build_query("a", 1, q, 10) == -1, "query: a cap too small fails");

    {
        unsigned char b[64];
        int m, r;

        m = dns_build_query("example.com", 0x1234, q, sizeof q);
        r = rc_dns_build_a("example.com", 0x1234, b, sizeof b);
        check(m == 29 && r == m && memcmp(q, b, (size_t)m) == 0,
              "build_a: byte-identical to dns_build_query");
        m = dns_build_query("a.b", 7, q, sizeof q);
        r = rc_dns_build_a("a.b", 7, b, sizeof b);
        check(r == m && memcmp(q, b, (size_t)m) == 0, "build_a: two labels identical");
        check(rc_dns_build_a("", 1, b, sizeof b) == -1, "build_a: empty name rejected");
        check(rc_dns_build_a("a.", 1, b, sizeof b) == -1, "build_a: trailing dot rejected");
        check(rc_dns_build_a("a..b", 1, b, sizeof b) == -1, "build_a: empty label rejected");
        check(rc_dns_build_a("a", 1, b, 15) == -1, "build_a: a cap too small fails");
    }
}

static void test_dns_read_name(void)
{
    unsigned char p[64];
    char name[128];
    int next, r;

    memset(p, 0, sizeof p);
    p[12] = 3; p[13] = 'a'; p[14] = 'b'; p[15] = 'c'; p[16] = 0;
    next = -1;
    r = dns_read_name(p, 24, 12, name, sizeof name, &next);
    check(r == 3 && strcmp(name, "abc") == 0 && next == 17,
          "read_name: an uncompressed name and the next offset");

    p[20] = 0xC0; p[21] = 12;
    next = -1;
    r = dns_read_name(p, 24, 20, name, sizeof name, &next);
    check(r == 3 && strcmp(name, "abc") == 0 && next == 22,
          "read_name: a compression pointer is followed");

    p[20] = 0xC0; p[21] = 20;
    check(dns_read_name(p, 24, 20, name, sizeof name, &next) == -1,
          "read_name: a pointer to itself is rejected");

    p[20] = 0xC0; p[21] = 0xFF;
    check(dns_read_name(p, 24, 20, name, sizeof name, &next) == -1,
          "read_name: an out-of-range pointer is rejected");

    p[20] = 0x40;
    check(dns_read_name(p, 24, 20, name, sizeof name, &next) == -1,
          "read_name: the reserved 0x40 form is rejected");

    memset(p, 0, sizeof p);
    p[12] = 3; p[13] = 'a'; p[14] = 'b'; p[15] = 'c'; p[16] = 0;
    check(dns_read_name(p, 24, 12, name, 3, &next) == -1,
          "read_name: a name that does not fit the output cap is rejected");

    memset(p, 0, sizeof p);
    for (r = 0; r < 18; r++) {
        p[12 + 2 * r] = 0xC0;
        p[13 + 2 * r] = (unsigned char)(14 + 2 * r);
    }
    p[12 + 2 * 18] = 0;
    check(dns_read_name(p, 64, 12, name, sizeof name, &next) == -1,
          "read_name: more than DNS_MAX_PTR_HOPS pointers is rejected");

    check(dns_read_name(p, 0, 0, name, sizeof name, &next) == -1,
          "read_name: an empty packet is rejected");
}

/* Build the canonical reply for question "a.com" id 0x1234 in buf; returns
 * its length. The answer name is a pointer to the question (0xC00C). */
static int build_reply(unsigned char *buf)
{
    int n = 0;

    memset(buf, 0, 64);
    buf[n++] = 0x12; buf[n++] = 0x34;
    buf[n++] = 0x81; buf[n++] = 0x80;           /* QR, RD, RA */
    buf[n++] = 0; buf[n++] = 1;                 /* QDCOUNT */
    buf[n++] = 0; buf[n++] = 1;                 /* ANCOUNT */
    buf[n++] = 0; buf[n++] = 0;
    buf[n++] = 0; buf[n++] = 0;
    buf[n++] = 1; buf[n++] = 'a';
    buf[n++] = 3; buf[n++] = 'c'; buf[n++] = 'o'; buf[n++] = 'm';
    buf[n++] = 0;
    buf[n++] = 0; buf[n++] = 1;                 /* QTYPE A */
    buf[n++] = 0; buf[n++] = 1;                 /* QCLASS IN */
    buf[n++] = 0xC0; buf[n++] = 12;             /* answer name -> question */
    buf[n++] = 0; buf[n++] = 1;                 /* TYPE A */
    buf[n++] = 0; buf[n++] = 1;                 /* CLASS IN */
    buf[n++] = 0; buf[n++] = 0; buf[n++] = 0; buf[n++] = 60;   /* TTL */
    buf[n++] = 0; buf[n++] = 4;                 /* RDLENGTH */
    buf[n++] = 1; buf[n++] = 2; buf[n++] = 3; buf[n++] = 4;
    return n;
}

static void test_dns_reply(void)
{
    unsigned char pkt[64];
    dns_reply rep;
    ip4_addr addrs[8];
    int len = build_reply(pkt), n;

    check(dns_parse_reply(pkt, len, &rep) == 0, "reply: a well-formed A reply parses");
    check(rep.id == 0x1234 && rep.ancount == 1 && rep.naddrs == 1 &&
          rep.addrs[0] == 0x01020304u, "reply: id, count and address");
    check(strcmp(rep.qname, "a.com") == 0, "reply: the question name round-trips");

    n = rc_dns_accept_multi(pkt, len, 0x1234, "a.com", addrs, 8, &rep);
    check(n == 1 && addrs[0] == 0x01020304u, "accept: id and name match");
    check(rc_dns_accept_multi(pkt, len, 0x4321, "a.com", addrs, 8, &rep) == -1,
          "accept: a wrong id is rejected");
    check(rc_dns_accept_multi(pkt, len, 0x1234, "b.com", addrs, 8, &rep) == -1,
          "accept: a wrong question name is rejected");
    check(rc_dns_accept_multi(pkt, len, 0x1234, "A.COM", addrs, 8, &rep) == 1,
          "accept: the question name matches case-insensitively");

    pkt[3] = 0x83;                              /* NXDOMAIN */
    check(dns_parse_reply(pkt, len, &rep) == 0 && rep.rcode == 3, "reply: NXDOMAIN rcode");
    check(rc_dns_accept_multi(pkt, len, 0x1234, "a.com", addrs, 8, &rep) == -1,
          "accept: NXDOMAIN is a failure");
    pkt[3] = 0x80;

    pkt[2] |= 0x02;                             /* TC */
    check(dns_parse_reply(pkt, len, &rep) == 0 && rep.tc == 1, "reply: truncated flag");
    check(rc_dns_accept_multi(pkt, len, 0x1234, "a.com", addrs, 8, &rep) == -1,
          "accept: a truncated reply is a failure");
    pkt[2] &= (unsigned char)~0x02;

    check(dns_parse_reply(pkt, 11, &rep) == -1, "reply: shorter than a header is malformed");
    check(dns_parse_reply(pkt, 13, &rep) == -1, "reply: a cut question is malformed");
    check(dns_parse_reply(pkt, 25, &rep) == 0 && rep.naddrs == 0,
          "reply: a truncated answer section yields no addresses");
    check(rc_dns_accept_multi(pkt, 25, 0x1234, "a.com", addrs, 8, &rep) == -1,
          "accept: a truncated answer section is a failure");
    check(dns_parse_reply(pkt, len - 2, &rep) == -1,
          "reply: RDLENGTH past the packet is malformed");

    pkt[2] &= (unsigned char)~0x80;             /* a query, not a response */
    check(dns_parse_reply(pkt, len, &rep) == -1, "reply: a non-response is rejected");
    pkt[2] |= 0x80;

    {
        unsigned char multi[80];
        int mlen = build_reply(multi);
        multi[7] = 2;                           /* ANCOUNT 2 */
        multi[mlen++] = 0xC0; multi[mlen++] = 12;       /* answer name */
        multi[mlen++] = 0; multi[mlen++] = 1;           /* TYPE A */
        multi[mlen++] = 0; multi[mlen++] = 1;           /* CLASS IN */
        multi[mlen++] = 0; multi[mlen++] = 0; multi[mlen++] = 0; multi[mlen++] = 30;
        multi[mlen++] = 0; multi[mlen++] = 4;
        multi[mlen++] = 5; multi[mlen++] = 6; multi[mlen++] = 7; multi[mlen++] = 8;
        n = rc_dns_accept_multi(multi, mlen, 0x1234, "a.com", addrs, 8, &rep);
        check(n == 2 && addrs[0] == 0x01020304u && addrs[1] == 0x05060708u,
              "accept: several A records are returned");
        n = rc_dns_accept_multi(multi, mlen, 0x1234, "a.com", addrs, 1, &rep);
        check(n == 1, "accept: the caller's cap bounds the list");
    }

    {
        int zlen = build_reply(pkt);
        pkt[6] = 0; pkt[7] = 0;                 /* no answers */
        check(rc_dns_accept_multi(pkt, zlen, 0x1234, "a.com", addrs, 8, &rep) == -1,
              "accept: an empty answer section is a failure");
    }

    {
        /* The resolver's lean first-A decode against the same packets. */
        ip4_addr one;

        len = build_reply(pkt);
        check(rc_dns_first_a(pkt, len, 0x1234, "a.com", &one) == 0 &&
              one == 0x01020304u, "first_a: a good reply yields the address");
        check(rc_dns_first_a(pkt, len, 0x4321, "a.com", &one) == -1,
              "first_a: a wrong id is rejected");
        check(rc_dns_first_a(pkt, len, 0x1234, "b.com", &one) == -1,
              "first_a: a wrong question name is rejected");
        check(rc_dns_first_a(pkt, len, 0x1234, "A.COM", &one) == 0,
              "first_a: the question name matches case-insensitively");
        check(rc_dns_first_a(pkt, 11, 0x1234, "a.com", &one) == -1,
              "first_a: shorter than a header is rejected");
        check(rc_dns_first_a(pkt, 13, 0x1234, "a.com", &one) == -1,
              "first_a: a cut question is rejected");
        check(rc_dns_first_a(pkt, 25, 0x1234, "a.com", &one) == -1,
              "first_a: a truncated answer section is rejected");
        check(rc_dns_first_a(pkt, len - 2, 0x1234, "a.com", &one) == -1,
              "first_a: RDLENGTH past the packet is rejected");
        pkt[3] = 0x83;                          /* NXDOMAIN */
        check(rc_dns_first_a(pkt, len, 0x1234, "a.com", &one) == -1,
              "first_a: NXDOMAIN is a failure");
        pkt[3] = 0x80;
        pkt[2] |= 0x02;                         /* TC */
        check(rc_dns_first_a(pkt, len, 0x1234, "a.com", &one) == -1,
              "first_a: a truncated reply is a failure");
        pkt[2] &= (unsigned char)~0x02;
        pkt[4] = 0; pkt[5] = 0;                 /* no question */
        check(rc_dns_first_a(pkt, len, 0x1234, "a.com", &one) == -1,
              "first_a: a reply with no question is rejected");
        pkt[4] = 0; pkt[5] = 1;
        pkt[6] = 0; pkt[7] = 0;                 /* no answers */
        check(rc_dns_first_a(pkt, len, 0x1234, "a.com", &one) == -1,
              "first_a: an empty answer section is a failure");
        pkt[6] = 0; pkt[7] = 1;
        pkt[2] &= (unsigned char)~0x80;         /* a query, not a response */
        check(rc_dns_first_a(pkt, len, 0x1234, "a.com", &one) == -1,
              "first_a: a non-response is rejected");
        pkt[2] |= 0x80;
    }
}

static void test_text(void)
{
    char buf[24];
    unsigned char b[4];

    check(rc_ip4_format(0, buf, sizeof buf) == 7 && strcmp(buf, "0.0.0.0") == 0,
          "format: 0.0.0.0");
    check(rc_ip4_format(0xC0000202u, buf, sizeof buf) == 9 &&
          strcmp(buf, "192.0.2.2") == 0, "format: 192.0.2.2");
    check(rc_ip4_format(0xCB0071FAu, buf, sizeof buf) == 14 &&
          strcmp(buf, "203.0.113.250") == 0, "format: three-digit octets");
    check(rc_ip4_format(0xFFFFFFFFu, buf, sizeof buf) == 15 &&
          strcmp(buf, "255.255.255.255") == 0, "format: 255.255.255.255");
    check(rc_ip4_format(1, buf, 8) == 0, "format: a cap below 16 fails");

    rc_ip4_bytes(0xC0000202u, b);
    check(b[0] == 10 && b[1] == 42 && b[2] == 0 && b[3] == 2,
          "bytes: wire order");
}

int main(void)
{
    test_hosts();
    test_reply_split();
    test_resolv();
    test_candidates();
    test_dns_encode();
    test_dns_build_query();
    test_dns_read_name();
    test_dns_reply();
    test_text();
    printf("resolve_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

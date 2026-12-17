/* Host unit tests for the route-table core (A2-1374; pure C, no SDK).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -o build/route_core_host_test \
 *       sdk/maux/common/route_host_test.c
 *   ./build/route_core_host_test
 *
 * Covers /etc/route.conf parsing (CIDR, netmask, metric, default, comments,
 * malformed lines), longest-prefix lookup with interface filtering and the
 * single-distro fallback, netd.conf -> sl0 synthesis, the driver-log interface
 * scan and the exact table/route-get text.
 */
#include <stdio.h>
#include <string.h>

#include "../include/route_core.h"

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

static int parse(const char *s, maux_route *tab, int max)
{
    return rt_parse(s, L(s), tab, max);
}

/* The default table text selected with a caller-owned static table (the core
 * has no table-sized frame of its own). */
static int lookup_default(unsigned ifaces, ip4_addr dst, maux_route *out)
{
    static maux_route tab[RT_MAX];
    int n = rt_parse(MAUX_ROUTE_DEFAULT_TEXT,
                     (int)strlen(MAUX_ROUTE_DEFAULT_TEXT), tab, RT_MAX);
    return rt_lookup(tab, n, ifaces, dst, out);
}

static void test_parse(void)
{
    maux_route tab[RT_MAX];
    int n;

    n = parse("192.0.2.0/24 dev w5100\n", tab, RT_MAX);
    check(n == 1 && tab[0].dst == 0xC0000200u && tab[0].mask == 0xFFFFFF00u &&
          tab[0].prefix == 24 && tab[0].iface == MAUX_IFACE_W5100 &&
          strcmp(tab[0].ifname, "w5100") == 0 && tab[0].metric == 0 &&
          tab[0].gateway == 0 && !tab[0].has_src,
          "parse: CIDR dest, dev, defaults");

    n = parse("192.0.2.55/24 dev w5100\n", tab, RT_MAX);
    check(n == 1 && tab[0].dst == 0xC0000200u, "parse: the host bits are masked away");

    n = parse("203.0.113.0/8 dev sl0\n", tab, RT_MAX);
    check(n == 1 && tab[0].iface == MAUX_IFACE_SL0 && strcmp(tab[0].ifname, "sl0") == 0,
          "parse: sl0 is a known interface");

    n = parse("203.0.113.0 netmask 255.255.255.0 dev cogs\n", tab, RT_MAX);
    check(n == 1 && tab[0].prefix == 24 && tab[0].mask == 0xFFFFFF00u &&
          tab[0].iface == MAUX_IFACE_COGS, "parse: netmask form");

    n = parse("1.2.3.4 netmask 255.255.255.255 dev w5100\n", tab, RT_MAX);
    check(n == 1 && tab[0].prefix == 32 && tab[0].mask == 0xFFFFFFFFu,
          "parse: a /32 netmask");

    n = parse("0.0.0.0 netmask 0.0.0.0 dev w5100\n", tab, RT_MAX);
    check(n == 1 && tab[0].prefix == 0 && tab[0].mask == 0,
          "parse: a /0 netmask");

    n = parse("1.2.3.4 dev cogs\n", tab, RT_MAX);
    check(n == 1 && tab[0].prefix == 32 && tab[0].dst == 0x01020304u,
          "parse: a bare address is a host route");

    n = parse("default dev w5100\n", tab, RT_MAX);
    check(n == 1 && tab[0].prefix == 0 && tab[0].mask == 0 && tab[0].dst == 0 &&
          tab[0].iface == MAUX_IFACE_W5100, "parse: default");

    n = parse("default dev w5100 via 192.0.2.1 metric 100 src 192.0.2.2\n", tab, RT_MAX);
    check(n == 1 && tab[0].gateway == 0xC0000201u && tab[0].metric == 100 &&
          tab[0].has_src && tab[0].src == 0xC0000202u,
          "parse: via, metric and src");

    n = parse("default dev w5100 metric 255\n", tab, RT_MAX);
    check(n == 1 && tab[0].metric == 255, "parse: metric 255");

    n = parse("203.0.113.0/8 dev w5100\n172.16.0.0/12 dev cogs\n", tab, RT_MAX);
    check(n == 2 && tab[0].iface == MAUX_IFACE_W5100 && tab[1].iface == MAUX_IFACE_COGS,
          "parse: two lines in order");

    n = parse("# a comment\n\n203.0.113.0/8 dev w5100 # tail\r\n\r\n", tab, RT_MAX);
    check(n == 1 && tab[0].dst == 0xCB007100u, "parse: comments, blanks and CRLF");

    n = parse("203.0.113.0/8\tdev\tw5100\n", tab, RT_MAX);
    check(n == 1, "parse: tab separators");

    n = parse("203.0.113.0/8 dev w5100", tab, RT_MAX);
    check(n == 1, "parse: no trailing newline");

    n = parse("203.0.113.0/8 dev w5100\nbogus line here\ndefault dev cogs\n", tab, RT_MAX);
    check(n == 2 && tab[0].iface == MAUX_IFACE_W5100 && tab[1].iface == MAUX_IFACE_COGS,
          "parse: a malformed line is skipped, neighbours kept");

    n = parse("203.0.113.0/8 dev eth0\n", tab, RT_MAX);
    check(n == 0, "parse: an unknown interface is skipped");

    n = parse("203.0.113.0/8\n", tab, RT_MAX);
    check(n == 0, "parse: a missing dev is skipped");

    n = parse("default via 1.1.1.1\n", tab, RT_MAX);
    check(n == 0, "parse: a default with no dev is skipped");

    n = parse("203.0.113.0/33 dev w5100\n", tab, RT_MAX);
    check(n == 0, "parse: a prefix over 32 is skipped");

    n = parse("203.0.113.0/0 dev w5100\n", tab, RT_MAX);
    check(n == 1 && tab[0].prefix == 0 && tab[0].dst == 0, "parse: /0 CIDR");

    n = parse("300.0.0.0/8 dev w5100\n", tab, RT_MAX);
    check(n == 0, "parse: a bad address is skipped");

    n = parse("203.0.113.0 netmask 255.0.255.0 dev w5100\n", tab, RT_MAX);
    check(n == 0, "parse: a non-contiguous netmask is skipped");

    n = parse("203.0.113.0 netmask 255.255.255.0\n", tab, RT_MAX);
    check(n == 0, "parse: a netmask line with no dev is skipped");

    n = parse("default dev w5100 metric abc\n", tab, RT_MAX);
    check(n == 0, "parse: a bad metric is skipped");

    n = parse("default dev w5100 metric 256\n", tab, RT_MAX);
    check(n == 0, "parse: a metric over 255 is skipped");

    n = parse("default dev w5100 via 1.2.3\n", tab, RT_MAX);
    check(n == 0, "parse: a bad via address is skipped");

    n = parse("default dev w5100 src 1.2.3.999\n", tab, RT_MAX);
    check(n == 0, "parse: a bad src address is skipped");

    n = parse("default dev w5100 foo bar\n", tab, RT_MAX);
    check(n == 0, "parse: an unknown keyword is skipped");

    n = parse("default dev w5100 via 1.1.1.1 metric 1 src 2.2.2.2 extra\n", tab, RT_MAX);
    check(n == 0, "parse: trailing junk is skipped");

    n = rt_parse("", 0, tab, RT_MAX);
    check(n == 0, "parse: empty text");
    n = parse("# nothing\n", tab, RT_MAX);
    check(n == 0, "parse: comment-only text");

    {
        static const char many[] =
            "1.0.0.0/8 dev w5100\n2.0.0.0/8 dev w5100\n3.0.0.0/8 dev w5100\n"
            "4.0.0.0/8 dev w5100\n5.0.0.0/8 dev w5100\n6.0.0.0/8 dev w5100\n"
            "7.0.0.0/8 dev w5100\n8.0.0.0/8 dev w5100\n9.0.0.0/8 dev w5100\n"
            "203.0.113.0/8 dev w5100\n11.0.0.0/8 dev w5100\n12.0.0.0/8 dev w5100\n"
            "13.0.0.0/8 dev w5100\n14.0.0.0/8 dev w5100\n15.0.0.0/8 dev w5100\n"
            "16.0.0.0/8 dev w5100\n17.0.0.0/8 dev w5100\n18.0.0.0/8 dev w5100\n"
            "19.0.0.0/8 dev w5100\n20.0.0.0/8 dev w5100\n21.0.0.0/8 dev w5100\n"
            "22.0.0.0/8 dev w5100\n23.0.0.0/8 dev w5100\n24.0.0.0/8 dev w5100\n"
            "25.0.0.0/8 dev w5100\n26.0.0.0/8 dev w5100\n27.0.0.0/8 dev w5100\n"
            "28.0.0.0/8 dev w5100\n29.0.0.0/8 dev w5100\n30.0.0.0/8 dev w5100\n"
            "31.0.0.0/8 dev w5100\n32.0.0.0/8 dev w5100\n";
        n = parse(many, tab, RT_MAX);
        check(n == RT_MAX, "parse: the table is capped at RT_MAX");
        check(tab[RT_MAX - 1].dst == 0x20000000u, "parse: the cap keeps file order");
    }
}

static void test_prefix(void)
{
    check(rt_prefix_from_mask(0xFFFFFFFFu) == 32, "prefix: /32");
    check(rt_prefix_from_mask(0) == 0, "prefix: /0");
    check(rt_prefix_from_mask(0xFFFFFF00u) == 24, "prefix: /24");
    check(rt_prefix_from_mask(0xFFFE0000u) == 15, "prefix: /15");
    check(rt_prefix_from_mask(0xFF00FF00u) == -1, "prefix: a non-contiguous mask is -1");
    check(rt_prefix_from_mask(0x7FFFFFFFu) == -1, "prefix: a mask that does not start at 1");

    check(rt_mask_from_prefix(24) == 0xFFFFFF00u, "mask: /24");
    check(rt_mask_from_prefix(0) == 0, "mask: /0");
    check(rt_mask_from_prefix(32) == 0xFFFFFFFFu, "mask: /32");
    check(rt_mask_from_prefix(15) == 0xFFFE0000u, "mask: /15");
}

static void test_lookup(void)
{
    maux_route tab[RT_MAX], out;
    const char *s;
    int n, r;

    s = "192.0.2.0/24 dev w5100\n"
        "192.0.2.0/28 dev cogs\n"
        "default dev w5100 via 192.0.2.1 metric 100\n";
    n = parse(s, tab, RT_MAX);

    r = rt_lookup(tab, n, MAUX_IFACE_CHIPS, 0xC0000205u, &out);
    check(r == 0 && out.prefix == 28 && out.iface == MAUX_IFACE_COGS,
          "lookup: longest prefix wins");

    r = rt_lookup(tab, n, MAUX_IFACE_CHIPS, 0xC00002C8u, &out);
    check(r == 0 && out.prefix == 24 && out.iface == MAUX_IFACE_W5100,
          "lookup: the /24 catches the rest of the subnet");

    r = rt_lookup(tab, n, MAUX_IFACE_CHIPS, 0x08080808u, &out);
    check(r == 0 && out.prefix == 0 && out.gateway == 0xC0000201u &&
          out.iface == MAUX_IFACE_W5100, "lookup: the default matches off-subnet");

    r = rt_lookup(tab, n, MAUX_IFACE_W5100, 0xC0000205u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_W5100,
          "lookup: a route on an absent iface is skipped");

    s = "default dev w5100 metric 100\n"
        "default dev cogs metric 50\n";
    n = parse(s, tab, RT_MAX);
    r = rt_lookup(tab, n, MAUX_IFACE_CHIPS, 0x08080808u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_COGS && out.metric == 50,
          "lookup: the lower metric wins a prefix tie");
    r = rt_lookup(tab, n, MAUX_IFACE_W5100, 0x08080808u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_W5100,
          "lookup: the metric tie-break respects the interfaces present");

    s = "default dev w5100 metric 100\n"
        "default dev cogs metric 100\n";
    n = parse(s, tab, RT_MAX);
    r = rt_lookup(tab, n, MAUX_IFACE_CHIPS, 0x08080808u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_W5100, "lookup: an exact metric tie is file order");

    s = "192.0.2.0/24 dev w5100\n"
        "default dev w5100 via 192.0.2.1\n";
    n = parse(s, tab, RT_MAX);
    r = rt_lookup(tab, n, MAUX_IFACE_COGS, 0x08080808u, &out);
    check(r == 1 && out.iface == MAUX_IFACE_COGS && out.prefix == 0 &&
          strcmp(out.ifname, "cogs") == 0 && out.metric == 255 && out.gateway == 0,
          "lookup: one chip present falls back to it");
    r = rt_lookup(tab, n, MAUX_IFACE_COGS, 0xC0000205u, &out);
    check(r == 1 && out.iface == MAUX_IFACE_COGS,
          "lookup: the fallback also covers the absent interface's subnet");

    r = rt_lookup(tab, n, MAUX_IFACE_CHIPS, 0x08080808u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_W5100,
          "lookup: with both chips the default is used, no fallback");

    r = rt_lookup(tab, n, 0, 0x08080808u, &out);
    check(r == -1, "lookup: no interfaces and no match fails");

    s = "default dev sl0 via 198.51.100.1 metric 200\n";
    n = parse(s, tab, RT_MAX);
    r = rt_lookup(tab, n, MAUX_IFACE_COGS | MAUX_IFACE_SL0, 0x08080808u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_SL0,
          "lookup: an sl0 default is a real route, not a fallback");

    s = "1.2.3.4/32 dev w5100\n1.2.0.0/16 dev w5100\n";
    n = parse(s, tab, RT_MAX);
    r = rt_lookup(tab, n, MAUX_IFACE_W5100, 0x01020304u, &out);
    check(r == 0 && out.prefix == 32, "lookup: a host route beats a covering prefix");
    r = rt_lookup(tab, n, MAUX_IFACE_W5100, 0x01020404u, &out);
    check(r == 0 && out.prefix == 16, "lookup: the covering prefix catches the rest");

    s = "0.0.0.0/0 dev w5100\n";
    n = parse(s, tab, RT_MAX);
    r = rt_lookup(tab, n, MAUX_IFACE_W5100, 0x08080808u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_W5100,
          "lookup: an explicit /0 is a table route, not the fallback");
    r = rt_lookup(tab, n, MAUX_IFACE_COGS, 0x08080808u, &out);
    check(r == 1 && out.iface == MAUX_IFACE_COGS,
          "lookup: a /0 on an absent interface falls back instead");
}

static void test_sl0(void)
{
    maux_route tab[RT_MAX];
    const char *s;
    int n;

    s = "ip 198.51.100.2\nmask 255.255.255.0\ngw 198.51.100.1\n";
    n = rt_sl0_routes(s, L(s), tab, 0, RT_MAX);
    check(n == 2, "sl0: the link route and the default are appended");
    check(tab[0].dst == 0xC6336400u && tab[0].prefix == 24 &&
          tab[0].iface == MAUX_IFACE_SL0 && tab[0].metric == 0 &&
          strcmp(tab[0].ifname, "sl0") == 0, "sl0: the link route is ip & mask");
    check(tab[1].prefix == 0 && tab[1].gateway == 0xC6336401u &&
          tab[1].metric == 200 && tab[1].iface == MAUX_IFACE_SL0,
          "sl0: the default carries the conf gateway");

    s = "ip 198.51.100.2\nmask 255.255.255.0\n";
    n = rt_sl0_routes(s, L(s), tab, 0, RT_MAX);
    check(n == 1 && tab[0].prefix == 24, "sl0: no gateway, no default");

    s = "gw 198.51.100.1\n";
    n = rt_sl0_routes(s, L(s), tab, 0, RT_MAX);
    check(n == 1 && tab[0].prefix == 0 && tab[0].gateway == 0xC6336401u,
          "sl0: a gateway without ip/mask still yields the default");

    s = "ip nope\nmask 255.255.255.0\n";
    n = rt_sl0_routes(s, L(s), tab, 0, RT_MAX);
    check(n == 0, "sl0: malformed values append nothing");

    s = "ip 198.51.100.2\nmask 255.0.255.0\ngw 198.51.100.1\n";
    n = rt_sl0_routes(s, L(s), tab, 0, RT_MAX);
    check(n == 1 && tab[0].prefix == 0, "sl0: a non-contiguous mask drops the link route");

    s = "ip 198.51.100.2\nmask 255.255.255.0\ngw 198.51.100.1\n";
    n = rt_sl0_routes(s, L(s), tab, RT_MAX, RT_MAX);
    check(n == RT_MAX, "sl0: a full table is left alone");
}

static void test_dmesg(void)
{
    const char *s;

    s = "Driver w5100: W5100 slot 3\n";
    check(rt_ifaces_from_dmesg((const unsigned char *)s, (unsigned)L(s)) == MAUX_IFACE_W5100,
          "dmesg: the w5100 tag and slot");
    s = "Driver cogs: CoGS slot 5 fw 1.36\n";
    check(rt_ifaces_from_dmesg((const unsigned char *)s, (unsigned)L(s)) == MAUX_IFACE_COGS,
          "dmesg: the cogs tag and slot");
    s = "Driver cogs: CoGS slot 5 fw 1.36\nDriver w5100: W5100 slot 4\n";
    check(rt_ifaces_from_dmesg((const unsigned char *)s, (unsigned)L(s)) ==
          MAUX_IFACE_CHIPS, "dmesg: both tags");
    s = "Driver w5100: no W5100 found\n";
    check(rt_ifaces_from_dmesg((const unsigned char *)s, (unsigned)L(s)) == 0,
          "dmesg: the no-card line does not count");
    s = "Driver cogs: no CoGS found\n";
    check(rt_ifaces_from_dmesg((const unsigned char *)s, (unsigned)L(s)) == 0,
          "dmesg: a cogs no-card line does not count");
    s = "hello world\n";
    check(rt_ifaces_from_dmesg((const unsigned char *)s, (unsigned)L(s)) == 0,
          "dmesg: unrelated text");
    check(rt_ifaces_from_dmesg((const unsigned char *)"", 0) == 0, "dmesg: empty log");
    s = "Driver w5100: W5100 slot 0\n";
    check(rt_ifaces_from_dmesg((const unsigned char *)s, (unsigned)L(s)) == 0,
          "dmesg: slot 0 is not a card");

    {
        unsigned char hi[] = "Driver w5100: W5100 slot 3\n";
        unsigned i;
        for (i = 0; i < sizeof hi - 1; i++)
            hi[i] |= 0x80;
        check(rt_ifaces_from_dmesg(hi, (unsigned)sizeof hi - 1) == MAUX_IFACE_W5100,
              "dmesg: high-bit text still matches");
    }

    {
        /* The tag split across two reads must not match (each call sees a
         * window; the caller reads the log whole, so its tags are contiguous). */
        const char *a = "Driver w5100: W5100 sl";
        check(rt_ifaces_from_dmesg((const unsigned char *)a, (unsigned)L(a)) == 0,
              "dmesg: an incomplete tag does not match");
    }
}

static void test_defaults(void)
{
    maux_route out;
    int r;

    r = lookup_default(MAUX_IFACE_W5100, 0xC0000209u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_W5100 && out.prefix == 24 &&
          out.has_src && out.src == 0xC0000202u,
          "defaults: the W5100 subnet");
    r = lookup_default(MAUX_IFACE_W5100, 0xCB007109u, &out);
    check(r == 0 && out.prefix == 0 && out.gateway == 0xC0000201u,
          "defaults: off-subnet uses the W5100 default");
    r = lookup_default(MAUX_IFACE_CHIPS, 0x08080808u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_W5100 && out.metric == 100,
          "defaults: the W5100 default wins when both chips are present");
    r = lookup_default(MAUX_IFACE_COGS, 0xCB007109u, &out);
    check(r == 0 && out.iface == MAUX_IFACE_COGS && out.prefix == 24,
          "defaults: the CoGS subnet on a CoGS machine");
    r = lookup_default(MAUX_IFACE_COGS, 0x08080808u, &out);
    check(r == 1 && out.iface == MAUX_IFACE_COGS && out.metric == 255,
          "defaults: a CoGS-only machine falls back");
    r = lookup_default(0, 0x08080808u, &out);
    check(r == -1, "defaults: no interfaces means no route");
}

static void test_format(void)
{
    maux_route tab[RT_MAX];
    char text[512], line[128];
    int n, len;

    n = parse("5.6.7.0/24 dev w5100\n"
              "default dev cogs via 203.0.113.1 metric 10\n", tab, RT_MAX);
    len = rt_format_table(tab, n, MAUX_IFACE_W5100 | MAUX_IFACE_COGS, text, sizeof text);
    check(len == L(
          "Kernel IP routing table\n"
          "Destination     Gateway         Genmask         Flags Metric Iface\n"
          "5.6.7.0  0.0.0.0  255.255.255.0  U   0  w5100\n"
          "0.0.0.0  203.0.113.1  0.0.0.0  UG  10  cogs\n") &&
          strcmp(text,
          "Kernel IP routing table\n"
          "Destination     Gateway         Genmask         Flags Metric Iface\n"
          "5.6.7.0  0.0.0.0  255.255.255.0  U   0  w5100\n"
          "0.0.0.0  203.0.113.1  0.0.0.0  UG  10  cogs\n") == 0,
          "format: the exact table text");

    len = rt_format_table(tab, n, MAUX_IFACE_W5100, text, sizeof text);
    check(len > 0 && strstr(text, "cogs") == 0 && strstr(text, "w5100") != 0,
          "format: absent interfaces are filtered out");

    len = rt_format_table(tab, n, MAUX_IFACE_CHIPS, text, 10);
    check(len == -1, "format: a cap too small fails");

    {
        maux_route r;
        const char *s = "192.0.2.0/24 dev w5100 src 192.0.2.2 metric 0\n";
        parse(s, tab, RT_MAX);
        rt_lookup(tab, 1, MAUX_IFACE_W5100, 0xC0000237u, &r);
        len = rt_format_get(0xC0000237u, &r, line, sizeof line);
        check(len == L("192.0.2.55 dev w5100 src 192.0.2.2 metric 0\n") &&
              strcmp(line, "192.0.2.55 dev w5100 src 192.0.2.2 metric 0\n") == 0,
              "get: on-link route with src");
    }
    {
        maux_route r;
        parse("default dev w5100 via 192.0.2.1 metric 100\n", tab, RT_MAX);
        rt_lookup(tab, 1, MAUX_IFACE_W5100, 0x08080808u, &r);
        len = rt_format_get(0x08080808u, &r, line, sizeof line);
        check(len == L("8.8.8.8 via 192.0.2.1 dev w5100 metric 100\n") &&
              strcmp(line, "8.8.8.8 via 192.0.2.1 dev w5100 metric 100\n") == 0,
              "get: default route with a gateway");
    }
    {
        maux_route r;
        parse("192.0.2.0/24 dev w5100\n", tab, RT_MAX);
        rt_lookup(tab, 1, MAUX_IFACE_COGS, 0x08080808u, &r);
        len = rt_format_get(0x08080808u, &r, line, sizeof line);
        check(len == L("8.8.8.8 dev cogs metric 255\n") &&
              strcmp(line, "8.8.8.8 dev cogs metric 255\n") == 0,
              "get: the synthesized fallback");
    }

    {
        char m[8];
        check(rt_u8_dec(0, m, sizeof m) == 1 && strcmp(m, "0") == 0, "metric text: 0");
        check(rt_u8_dec(7, m, sizeof m) == 1 && strcmp(m, "7") == 0, "metric text: 7");
        check(rt_u8_dec(100, m, sizeof m) == 3 && strcmp(m, "100") == 0, "metric text: 100");
        check(rt_u8_dec(255, m, sizeof m) == 3 && strcmp(m, "255") == 0, "metric text: 255");
    }
}

int main(void)
{
    test_parse();
    test_prefix();
    test_lookup();
    test_sl0();
    test_dmesg();
    test_defaults();
    test_format();
    printf("route_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

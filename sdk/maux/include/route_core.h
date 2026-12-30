/* route_core.h -- pure-C parser and longest-prefix-match selector for the
 * Linux-style route table (A2-1374).
 *
 * No maux SDK calls: gcc compiles and tests exactly what the target builds.
 *
 * /etc/route.conf, one route per line:
 *   default | <dest> | <dest>/<prefix> | <dest> netmask <mask>
 *       dev w5100|cogs|sl0 [via <gateway>] [metric <n>] [src <addr>]
 *
 * Lines are matched by longest prefix first, lowest metric second. A route
 * whose interface is not up is skipped, so the same file works on a machine
 * with only the W5100 and on one with only a CoGS. When exactly one chip
 * interface (w5100 or cogs) is present and nothing matches, the selector
 * synthesizes a fallback route out of that interface -- the single-distro
 * fallback that keeps a one-chip machine reachable with no default line.
 */
#ifndef MAUX_ROUTE_CORE_H
#define MAUX_ROUTE_CORE_H

#include <string.h>

#include "../../../os/maux/netd/ipv4_core.h"
#include "ipv4_text.h"

#define RT_MAX        32    /* routes kept from one file */
#define RT_TOK_MAX    24    /* longest token */

/* Interface presence bits (maux_ifaces_up). */
#define MAUX_IFACE_W5100 0x01u
#define MAUX_IFACE_COGS   0x02u
#define MAUX_IFACE_SL0    0x04u
#define MAUX_IFACE_CHIPS  (MAUX_IFACE_W5100 | MAUX_IFACE_COGS)

typedef struct {
    ip4_addr dst;               /* the network address (already masked) */
    ip4_addr mask;
    ip4_addr gateway;           /* 0 when there is none */
    ip4_addr src;               /* optional preferred source */
    unsigned char prefix;       /* mask bits */
    unsigned char iface;        /* one MAUX_IFACE_* bit */
    unsigned char metric;       /* lower wins */
    unsigned char has_src;
    char ifname[8];
} maux_route;

/* The built-in table used when /etc/route.conf is absent or empty. The W5100
 * link and its host gateway use RFC 5737 documentation addresses and the CoGS
 * subnet is a second documentation network; the metric picks the W5100 default
 * when both chips are present. The sl0 routes are synthesized from netd.conf
 * by rt_sl0_routes(), so the serial link participates without being duplicated
 * here. A private adapter may override the default at compile time with
 * -DMAUX_ROUTE_DEFAULT_TEXT=...; the neutral default stays public-safe. */
#ifndef MAUX_ROUTE_DEFAULT_TEXT
#define MAUX_ROUTE_DEFAULT_TEXT \
    "192.0.2.0/24 dev w5100 src 192.0.2.2\n" \
    "198.51.100.0/24 dev cogs\n" \
    "default dev w5100 via 192.0.2.1 metric 100 src 192.0.2.2\n"
#endif

static inline int rt_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* NUL-terminated token equality. Manual on purpose: LLVM-MOS inlines a libc
 * string compare at every call site, and the parser has a dozen keyword tests
 * (A2-1374: that inlining alone was most of a 6.8 KiB rt_parse). */
static MAUX_NOINLINE int rt_eq(const char *a, const char *b)
{
    while (*b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == '\0';
}

/* Copy one whitespace-delimited token; '#' ends the line. Returns its length,
 * 0 at the end of the line, or -1 when the token does not fit. */
static MAUX_NOINLINE int rt_tok(const char *text, int end, int *pos, char *out, int cap)
{
    int i = *pos, n = 0;

    while (i < end && rt_space(text[i]))
        i++;
    if (i >= end || text[i] == '#') {
        *pos = end;
        return 0;
    }
    while (i < end && !rt_space(text[i])) {
        if (text[i] == '#') {
            i = end;
            break;
        }
        if (n + 1 >= cap)
            return -1;
        out[n++] = text[i++];
    }
    out[n] = '\0';
    *pos = i;
    return n;
}

/* Decimal 0..255; -1 on anything else. */
static MAUX_NOINLINE int rt_udec(const char *s)
{
    int v = 0, digits = 0;

    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        if (v > 255)
            return -1;
        digits++;
        s++;
    }
    return *s == '\0' && digits > 0 ? v : -1;
}

static MAUX_NOINLINE ip4_addr rt_mask_from_prefix(int prefix)
{
    if (prefix <= 0)
        return 0;
    if (prefix >= 32)
        return 0xFFFFFFFFu;
    return (ip4_addr)(0xFFFFFFFFu << (32 - prefix));
}

/* Contiguous-mask length, 0 for 0.0.0.0, or -1 for a non-contiguous mask. */
static MAUX_NOINLINE int rt_prefix_from_mask(ip4_addr mask)
{
    int i, seen_zero = 0, prefix = 0;

    for (i = 0; i < 32; i++) {
        ip4_addr bit = (mask >> (31 - i)) & 1u;
        if (bit) {
            if (seen_zero)
                return -1;
            prefix++;
        } else {
            seen_zero = 1;
        }
    }
    return prefix;
}

/* Append the sl0 routes a readable netd.conf carries: the link subnet from
 * ip/mask and, when gw is set, the serial default via it. Returns the new
 * route count (malformed values leave their field unset and append nothing). */static MAUX_NOINLINE int rt_sl0_routes(const char *conf, int len, maux_route *tab, int n, int max)
{
    ip4_addr ip = 0, mask = 0, gw = 0;
    int have_ip = 0, have_mask = 0, have_gw = 0, i = 0;

    while (i < len) {
        int eol = i, p = i, kl, vl;
        char key[16], val[16];

        while (eol < len && conf[eol] != '\n')
            eol++;
        kl = rt_tok(conf, eol, &p, key, sizeof key);
        vl = kl > 0 ? rt_tok(conf, eol, &p, val, sizeof val) : 0;
        if (kl > 0 && vl > 0) {
            if (rt_eq(key, "ip")) {
                if (ip4t_parse(val, &ip))
                    have_ip = 1;
            } else if (rt_eq(key, "mask")) {
                if (ip4t_parse(val, &mask))
                    have_mask = 1;
            } else if (rt_eq(key, "gw")) {
                if (ip4t_parse(val, &gw))
                    have_gw = 1;
            }
        }
        i = eol + 1;
    }
    if (n < max && have_ip && have_mask) {
        int pfx = rt_prefix_from_mask(mask);
        if (pfx >= 0) {
            maux_route *r = &tab[n++];
            memset(r, 0, sizeof *r);
            r->dst = ip & mask;
            r->mask = mask;
            r->prefix = (unsigned char)pfx;
            r->iface = MAUX_IFACE_SL0;
            r->ifname[0] = 's'; r->ifname[1] = 'l'; r->ifname[2] = '0';
            r->ifname[3] = '\0';
        }
    }
    if (n < max && have_gw) {
        maux_route *r = &tab[n++];
        memset(r, 0, sizeof *r);
        r->gateway = gw;
        r->iface = MAUX_IFACE_SL0;
        r->metric = 200;
        r->ifname[0] = 's'; r->ifname[1] = 'l'; r->ifname[2] = '0';
        r->ifname[3] = '\0';
    }
    return n;
}

static MAUX_NOINLINE unsigned rt_iface_bit(const char *name)
{
    if (rt_eq(name, "w5100"))
        return MAUX_IFACE_W5100;
    if (rt_eq(name, "cogs"))
        return MAUX_IFACE_COGS;
    if (rt_eq(name, "sl0"))
        return MAUX_IFACE_SL0;
    return 0;
}

/* Parse a table. Returns the number of valid routes (malformed or unknown
 * lines are skipped, never half-stored). Tokens are consumed one at a time,
 * so the whole parser costs one token-sized frame, not a token matrix. */
static MAUX_NOINLINE int rt_parse(const char *text, int len, maux_route *tab, int max)
{
    int i = 0, n = 0;

    while (i < len && n < max) {
        int eol = i, p = i, ok = 1;
        char tok[RT_TOK_MAX];
        maux_route r;

        while (eol < len && text[eol] != '\n')
            eol++;
        i = eol + 1;
        memset(&r, 0, sizeof r);
        if (rt_tok(text, eol, &p, tok, RT_TOK_MAX) <= 0)
            continue;                       /* blank, comment-only or empty */
        if (rt_eq(tok, "default")) {
            r.dst = 0;
            r.mask = 0;
            r.prefix = 0;
        } else {
            char dst[16];
            const char *slash = strchr(tok, '/');
            int dl = slash ? (int)(slash - tok) : (int)strlen(tok);

            if (dl < 1 || dl >= (int)sizeof dst)
                continue;
            memcpy(dst, tok, (size_t)dl);
            dst[dl] = '\0';
            if (!ip4t_parse(dst, &r.dst))
                continue;
            if (slash) {
                int pfx = rt_udec(slash + 1);
                if (pfx < 0 || pfx > 32)
                    continue;
                r.prefix = (unsigned char)pfx;
                r.mask = rt_mask_from_prefix(pfx);
                r.dst &= r.mask;
            } else {
                r.prefix = 32;
                r.mask = 0xFFFFFFFFu;
            }
        }
        while (ok) {
            int tl = rt_tok(text, eol, &p, tok, RT_TOK_MAX);
            if (tl == 0)
                break;
            if (tl < 0) {
                ok = 0;
                break;
            }
            if (rt_eq(tok, "dev")) {
                unsigned bit;
                int k;
                tl = rt_tok(text, eol, &p, tok, RT_TOK_MAX);
                bit = tl > 0 ? rt_iface_bit(tok) : 0;
                if (!bit) {
                    ok = 0;
                    break;
                }
                r.iface = (unsigned char)bit;
                for (k = 0; tok[k] && k < (int)sizeof r.ifname - 1; k++)
                    r.ifname[k] = tok[k];
                r.ifname[k] = '\0';
            } else if (rt_eq(tok, "netmask")) {
                char m[16];
                ip4_addr mask;
                int pfx;
                if (rt_tok(text, eol, &p, m, sizeof m) <= 0 ||
                    !ip4t_parse(m, &mask)) {
                    ok = 0;
                    break;
                }
                pfx = rt_prefix_from_mask(mask);
                if (pfx < 0) {
                    ok = 0;
                    break;
                }
                r.prefix = (unsigned char)pfx;
                r.mask = mask;
                r.dst &= mask;
            } else if (rt_eq(tok, "via")) {
                if (rt_tok(text, eol, &p, tok, RT_TOK_MAX) <= 0 ||
                    !ip4t_parse(tok, &r.gateway)) {
                    ok = 0;
                    break;
                }
            } else if (rt_eq(tok, "metric")) {
                int m;
                if (rt_tok(text, eol, &p, tok, RT_TOK_MAX) <= 0) {
                    ok = 0;
                    break;
                }
                m = rt_udec(tok);
                if (m < 0) {
                    ok = 0;
                    break;
                }
                r.metric = (unsigned char)m;
            } else if (rt_eq(tok, "src")) {
                if (rt_tok(text, eol, &p, tok, RT_TOK_MAX) <= 0 ||
                    !ip4t_parse(tok, &r.src)) {
                    ok = 0;
                    break;
                }
                r.has_src = 1;
            } else {
                ok = 0;     /* unknown keyword: skip the whole line */
            }
        }
        if (!ok || !r.iface)
            continue;
        tab[n++] = r;
    }
    return n;
}

/* Longest-prefix match among routes whose interface bit is in ifaces_up.
 * Returns 0 with *out set from the table, 1 with a synthesized single-distro
 * fallback route, or -1 when nothing can carry dst. */
static MAUX_NOINLINE int rt_lookup(const maux_route *tab, int n, unsigned ifaces_up,
                            ip4_addr dst, maux_route *out)
{
    int best = -1, i;

    for (i = 0; i < n; i++) {
        const maux_route *r = &tab[i];
        if (!(r->iface & ifaces_up))
            continue;
        if ((dst & r->mask) != r->dst)
            continue;
        if (best < 0 ||
            r->prefix > tab[best].prefix ||
            (r->prefix == tab[best].prefix && r->metric < tab[best].metric))
            best = i;
    }
    if (best >= 0) {
        *out = tab[best];
        return 0;
    }
    {
        unsigned chips = ifaces_up & MAUX_IFACE_CHIPS;
        if (chips != 0 && (chips & (chips - 1u)) == 0) {    /* exactly one chip */
            const char *name = chips == MAUX_IFACE_W5100 ? "w5100" : "cogs";
            int k;
            memset(out, 0, sizeof *out);
            out->iface = (unsigned char)chips;
            out->metric = 255;
            for (k = 0; name[k]; k++)
                out->ifname[k] = name[k];
            out->ifname[k] = '\0';
            return 1;
        }
    }
    return -1;
}

static MAUX_NOINLINE int rt_append(char *out, int cap, int used, const char *s)
{
    int n = (int)strlen(s);

    if (used < 0 || used + n + 1 > cap)
        return -1;
    memcpy(out + used, s, (size_t)n);
    out[used + n] = '\0';
    return used + n;
}

static MAUX_NOINLINE int rt_ip4_format(ip4_addr a, char *out, int cap)
{
    return ip4t_format(a, out, cap);
}

static MAUX_NOINLINE int rt_u8_dec(unsigned v, char *out, int cap)
{
    int used = 0;

    if (v >= 100 && used + 1 < cap)
        out[used++] = (char)('0' + v / 100);
    if (v >= 10 && used + 1 < cap)
        out[used++] = (char)('0' + (v / 10) % 10);
    if (used + 1 < cap)
        out[used++] = (char)('0' + v % 10);
    out[used] = '\0';
    return used;
}

/* Numeric table dump, one eligible route per line. Returns the length written,
 * or -1 when it does not fit. */
static MAUX_NOINLINE int rt_format_table(const maux_route *tab, int n, unsigned ifaces_up,
                                  char *out, int cap)
{
    static const char hdr[] =
        "Kernel IP routing table\n"
        "Destination     Gateway         Genmask         Flags Metric Iface\n";
    int used = rt_append(out, cap, 0, hdr);
    int i;

    if (used < 0)
        return -1;
    for (i = 0; i < n; i++) {
        const maux_route *r = &tab[i];
        char d[16], g[16], m[16], met[8];
        int used_row;

        if (!(r->iface & ifaces_up))
            continue;
        rt_ip4_format(r->dst, d, sizeof d);
        rt_ip4_format(r->gateway, g, sizeof g);
        rt_ip4_format(r->mask, m, sizeof m);
        rt_u8_dec(r->metric, met, sizeof met);
        used_row = rt_append(out, cap, used, d);
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, "  ");
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, g);
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, "  ");
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, m);
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, r->gateway ? "  UG  " : "  U   ");
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, met);
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, "  ");
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, r->ifname);
        if (used_row >= 0)
            used_row = rt_append(out, cap, used_row, "\n");
        if (used_row < 0)
            return -1;
        used = used_row;
    }
    return used;
}

/* `route get` line: dest [via gw] dev iface [src addr] metric n. */
static MAUX_NOINLINE int rt_format_get(ip4_addr dst, const maux_route *r, char *out, int cap)
{
    char buf[16];
    int used = rt_ip4_format(dst, out, cap);

    if (used <= 0)
        return -1;
    if (r->gateway) {
        rt_ip4_format(r->gateway, buf, sizeof buf);
        used = rt_append(out, cap, used, " via ");
        if (used >= 0)
            used = rt_append(out, cap, used, buf);
        if (used < 0)
            return -1;
    }
    used = rt_append(out, cap, used, " dev ");
    if (used >= 0)
        used = rt_append(out, cap, used, r->ifname);
    if (used < 0)
        return -1;
    if (r->has_src) {
        rt_ip4_format(r->src, buf, sizeof buf);
        used = rt_append(out, cap, used, " src ");
        if (used >= 0)
            used = rt_append(out, cap, used, buf);
        if (used < 0)
            return -1;
    }
    rt_u8_dec(r->metric, buf, sizeof buf);
    used = rt_append(out, cap, used, " metric ");
    if (used >= 0)
        used = rt_append(out, cap, used, buf);
    if (used < 0)
        return -1;
    used = rt_append(out, cap, used, "\n");
    return used < 0 ? -1 : used;
}

/* Interface presence from the kernel driver log read at /var/log/dmesg: the
 * same bounded tags ping.c and w5100ctl scan. A tag with no slot digit after
 * it ("no W5100 found") does not count; bytes are read high-bit-tolerant. */
static MAUX_NOINLINE unsigned rt_ifaces_from_dmesg(const unsigned char *text, unsigned len)
{
    static const char wtag[] = "Driver w5100: W5100 slot ";
    static const char ctag[] = "Driver cogs: CoGS slot ";
    unsigned mask = 0, i, mw = 0, mc = 0;

    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)(text[i] & 0x7Fu);
        if (mw == sizeof wtag - 1) {
            if (c >= '1' && c <= '7')
                mask |= MAUX_IFACE_W5100;
            mw = 0;
        } else if (c == (unsigned char)wtag[mw]) {
            mw++;
        } else {
            mw = c == (unsigned char)wtag[0] ? 1u : 0u;
        }
        if (mc == sizeof ctag - 1) {
            if (c >= '1' && c <= '7')
                mask |= MAUX_IFACE_COGS;
            mc = 0;
        } else if (c == (unsigned char)ctag[mc]) {
            mc++;
        } else {
            mc = c == (unsigned char)ctag[0] ? 1u : 0u;
        }
    }
    return mask;
}

#endif /* MAUX_ROUTE_CORE_H */

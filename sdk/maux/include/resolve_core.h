/* resolve_core.h -- pure-C pieces of the shared Linux-style resolver (A2-1374).
 *
 * No maux SDK calls: gcc compiles and tests exactly what the target builds.
 * The RFC 1035 A-record codec is os/maux/netd/dns_core.h (the same one netd
 * and nslookup link), so the wire format is tested once and shared three ways.
 *
 * Resolution order (Linux-style, as much as a 65C02 needs):
 *   1. a dotted-quad IPv4 literal;
 *   2. /etc/hosts (comments, aliases, case-insensitive whole-field names);
 *   3. /etc/resolv.conf `nameserver` A query (and `search`/`domain` suffix
 *      candidates for a bare name);
 *   4. the optional transports (resolve.c): the CoGS RESOLVE hook, then the
 *      netd/a2netgw gateway when a caller allows it.
 *
 * Every parser is bounds-checked and truncation-safe: a file longer than its
 * cap, a missing trailing newline, CRLF, tabs and comments all end in a
 * defined result rather than a read past the buffer.
 */
#ifndef MAUX_RESOLVE_CORE_H
#define MAUX_RESOLVE_CORE_H

#include <string.h>

#include "../../../os/maux/netd/dns_core.h"   /* dns_* codec, ip4_addr, ip4_parse_dotted */
#include "ipv4_text.h"                    /* ip4t_parse/format/bytes: one impl */

/* The SDK's one dotted-quad parse/format, under the core's local names. */
#define rc_ip4_parse  ip4t_parse
#define rc_ip4_format ip4t_format
#define rc_ip4_bytes  ip4t_bytes

#define RC_MAX_ADDR   64    /* longest single address kept in a NUL list */
#define RC_MAX_ADDRS  8     /* addresses kept per lookup */
#define RC_OUT_BYTES  ((RC_MAX_ADDR + 1u) * RC_MAX_ADDRS)
#define RC_SEARCH_MAX 4     /* search domains kept */
#define RC_SEARCH_LEN 48    /* longest search domain kept (with NUL) */
#define RC_NAME_MAX   200   /* longest candidate name (name + . + domain + NUL) */

/* ---- small text helpers ---- */

static inline char rc_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

/* Exact token equality, manual: LLVM-MOS inlines a libc strcmp per call site
 * and the parsers only need "is this keyword X". */
static inline int rc_eq(const char *a, const char *b)
{
    while (*b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == '\0';
}

/* DNS names and /etc/hosts names are case-insensitive. */
static MAUX_NOINLINE int rc_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (rc_lower(*a) != rc_lower(*b))
            return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* Append one dotted address to a NUL-separated list. Returns 1 stored; 0 when
 * the token is empty, longer than an address slot, or does not fit. */
static MAUX_NOINLINE int rc_put(char *out, unsigned cap, unsigned *used,
                         const char *a, unsigned alen)
{
    unsigned i;
    if (alen == 0 || alen >= RC_MAX_ADDR)
        return 0;
    if (*used + alen + 1u > cap)
        return 0;
    for (i = 0; i < alen; i++)
        out[*used + i] = a[i];
    out[*used + alen] = '\0';
    *used += alen + 1u;
    return 1;
}

/* Split a NUL-separated address list (the gateway reply body or a resolver
 * result). Empty runs are dropped, a final entry without a trailing NUL is
 * accepted, and the list stops cleanly when out is full. */
static MAUX_NOINLINE int rc_addrs_split(const char *reply, unsigned len,
                                 char *out, unsigned cap)
{
    unsigned i = 0, used = 0;
    int n = 0;

    while (i < len) {
        unsigned s = i;
        while (i < len && reply[i] != '\0')
            i++;
        if (i > s && n < RC_MAX_ADDRS && rc_put(out, cap, &used, reply + s, i - s))
            n++;
        if (i < len)
            i++;               /* skip the separator */
    }
    return n;
}

/* Copy a NUL-terminated string; -1 when it does not fit. */
static MAUX_NOINLINE int rc_copy_str(char *out, int cap, const char *s)
{
    int n = (int)strlen(s);
    if (n + 1 > cap)
        return -1;
    memcpy(out, s, (size_t)n + 1u);
    return n;
}

/* Copy one whitespace-delimited token. Returns its length, 0 at the end of the
 * line, or -1 when the token is longer than out (which is then truncated); a
 * too-long token is still consumed, so a later token on the line survives. A
 * trailing CR is stripped. Shared by the hosts and resolv.conf parsers. */
static MAUX_NOINLINE int rc_tok(const char *text, int end, int *pos, char *out, int cap)
{
    int i = *pos, n = 0, over = 0;

    while (i < end && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r'))
        i++;
    while (i < end && text[i] != ' ' && text[i] != '\t' && text[i] != '\r') {
        if (n + 1 >= cap)
            over = 1;
        else
            out[n++] = text[i];
        i++;
    }
    out[n] = '\0';
    *pos = i;
    return over ? -1 : n;
}

/* ---- /etc/hosts ----
 *
 * Each line is "address name [name...]"; '#' starts a comment, blank lines are
 * skipped, fields are separated by spaces/tabs, and a trailing CR (CRLF file)
 * is ignored. Returns the number of matching addresses written to out as a
 * NUL-separated list (0 = the name is not present).
 */
static MAUX_NOINLINE int rc_hosts_lookup(const char *text, unsigned len, const char *name,
                                  char *out, unsigned cap)
{
    int i = 0, n = 0;
    unsigned used = 0;

    while (i < (int)len) {
        int eol = i, p = i, tl;
        char tok[RC_MAX_ADDR];
        char addr[RC_MAX_ADDR];

        while (eol < (int)len && text[eol] != '\n')
            eol++;
        tl = rc_tok(text, eol, &p, tok, sizeof tok);
        if (tl > 0 && tok[0] != '#') {
            int matched = 0, k;
            for (k = 0; k < tl; k++)
                addr[k] = tok[k];
            addr[k] = '\0';
            while ((tl = rc_tok(text, eol, &p, tok, sizeof tok)) != 0) {
                if (tl < 0)
                    continue;               /* an over-long token is skipped */
                if (tok[0] == '#')
                    break;
                if (rc_eq_ci(tok, name))
                    matched = 1;
            }
            if (matched && n < RC_MAX_ADDRS &&
                rc_put(out, cap, &used, addr, (unsigned)k))
                n++;
        }
        i = eol + 1;
    }
    return n;
}

/* First matching address as a raw value (the chip path's need): 0/-1. Stands
 * alone, without the list builder, so a chip-only client does not link
 * rc_hosts_lookup/rc_put (A2-1374: about 800 bytes in the nc/httpget image). */
static MAUX_NOINLINE int rc_hosts_first(const char *text, unsigned len,
                                       const char *name, ip4_addr *out)
{
    int i = 0;

    while (i < (int)len) {
        int eol = i, p = i, tl;
        char tok[RC_MAX_ADDR];
        char addr[RC_MAX_ADDR];

        while (eol < (int)len && text[eol] != '\n')
            eol++;
        tl = rc_tok(text, eol, &p, tok, sizeof tok);
        if (tl > 0 && tok[0] != '#') {
            int matched = 0, k;
            for (k = 0; k < tl; k++)
                addr[k] = tok[k];
            addr[k] = '\0';
            while ((tl = rc_tok(text, eol, &p, tok, sizeof tok)) != 0) {
                if (tl < 0)
                    continue;               /* an over-long token is skipped */
                if (tok[0] == '#')
                    break;
                if (rc_eq_ci(tok, name))
                    matched = 1;
            }
            if (matched)
                return rc_ip4_parse(addr, out) ? 0 : -1;
        }
        i = eol + 1;
    }
    return -1;
}

/* ---- /etc/resolv.conf ----
 *
 * Recognised keys, one directive per line: `nameserver <ip>` (the first one
 * wins; later lines are validated but ignored) and `search <domain>...` (first
 * RC_SEARCH_MAX kept). Other directives are ignored; an invalid nameserver
 * address is skipped. Returns 1 when a nameserver was taken. */
typedef struct {
    ip4_addr ns;                /* the first nameserver, valid when has_ns */
    int has_ns;
    char search[RC_SEARCH_MAX][RC_SEARCH_LEN];
    int nsearch;
} rc_resolv;

static MAUX_NOINLINE int rc_resolv_parse(const char *text, int len, rc_resolv *r)
{
    int i = 0;

    r->has_ns = 0;
    r->nsearch = 0;
    while (i < len) {
        int eol = i, p;
        char key[16];

        while (eol < len && text[eol] != '\n')
            eol++;
        p = i;
        if (rc_tok(text, eol, &p, key, sizeof key) > 0 && key[0] != '#') {
            if (rc_eq(key, "nameserver")) {
                char v[16];
                ip4_addr a;
                if (!r->has_ns && rc_tok(text, eol, &p, v, sizeof v) > 0 &&
                    rc_ip4_parse(v, &a)) {
                    r->ns = a;
                    r->has_ns = 1;
                }
            } else if (rc_eq(key, "search")) {
                char d[RC_SEARCH_LEN];
                int tl;
                while ((tl = rc_tok(text, eol, &p, d, sizeof d)) != 0) {
                    if (tl > 0 && r->nsearch < RC_SEARCH_MAX) {
                        int k;
                        for (k = 0; d[k]; k++)
                            r->search[r->nsearch][k] = d[k];
                        r->search[r->nsearch][k] = '\0';
                        r->nsearch++;
                    }
                }
            }
        }
        i = eol + 1;
    }
    return r->has_ns;
}

/* ---- search-list candidates ----
 *
 * A name with a dot is tried as-is. A bare name tries `<name>.<search>` for
 * each search domain first, then the bare name, bounded by RC_SEARCH_MAX.
 */
static MAUX_NOINLINE int rc_candidates(const char *name, const rc_resolv *r)
{
    return (strchr(name, '.') != 0 || r->nsearch == 0) ? 1 : r->nsearch + 1;
}

/* Write candidate i. Returns its length, or -1 when i is out of range or the
 * joined name does not fit. */
static MAUX_NOINLINE int rc_candidate(const char *name, const rc_resolv *r, int i,
                               char *out, int cap)
{
    if (strchr(name, '.') != 0 || r->nsearch == 0)
        return i == 0 ? rc_copy_str(out, cap, name) : -1;
    if (i < r->nsearch) {
        int nl = (int)strlen(name), sl = (int)strlen(r->search[i]);
        if (nl + sl + 2 > cap)
            return -1;
        memcpy(out, name, (size_t)nl);
        out[nl] = '.';
        memcpy(out + nl + 1, r->search[i], (size_t)sl + 1u);
        return nl + sl + 1;
    }
    return i == r->nsearch ? rc_copy_str(out, cap, name) : -1;
}

/* ---- DNS reply acceptance ----
 *
 * dns_parse_reply() validates the wire form; this adds the resolver's
 * transaction checks: our id, a response, rcode 0 (NXDOMAIN/REFUSED are
 * reported as failure), no truncation, and the question name answering ours
 * case-insensitively. Returns the number of A addresses copied (>= 1), or -1.
 */
static MAUX_NOINLINE int rc_dns_accept_multi(const unsigned char *pkt, int len, unsigned id,
                                      const char *qname, ip4_addr *out, int max,
                                      dns_reply *rep)
{
    int i, n = 0;

    if (dns_parse_reply(pkt, len, rep) != 0 || rep->id != id)
        return -1;
    if (rep->rcode != 0 || rep->tc)
        return -1;
    if (!rc_eq_ci(rep->qname, qname))
        return -1;
    for (i = 0; i < rep->naddrs && n < max; i++)
        out[n++] = rep->addrs[i];
    return n > 0 ? n : -1;
}

/* One hop wrapper so the compression reader is out of line: LLVM-MOS LTO
 * otherwise plants a copy of it at both dns_read_name call sites (A2-1374). */
static MAUX_NOINLINE int rc_read_name(const unsigned char *p, int len, int off,
                                      char *out, int cap, int *next)
{
    return dns_read_name(p, len, off, out, cap, next);
}

/* Lean first-A decode for the resolver's own path: the same wire rules as
 * rc_dns_accept_multi (response id, rcode 0, no truncation, a question that
 * matches ours case-insensitively, compression pointers and bounds through
 * dns_read_name) but it stops at the first A record, so a network client does
 * not link the full dns_parse_reply() with its rr-type table. Host-tested
 * against the same packets as the full decoder. Returns 0 and *out, or -1. */
static MAUX_NOINLINE int rc_dns_first_a(const unsigned char *p, int len, unsigned id,
                                        const char *qname, ip4_addr *out)
{
    char name[DNS_MAX_NAME];
    int off = 12, qd, an, i, next;

    if (len < 12)
        return -1;
    if ((((unsigned)p[0] << 8) | p[1]) != id)
        return -1;
    if (!(p[2] & 0x80) || (p[2] & 0x02))      /* not a response, or truncated */
        return -1;
    if ((p[3] & 0x0F) != 0)                   /* NXDOMAIN/REFUSED/other rcode */
        return -1;
    qd = ((int)p[4] << 8) | p[5];
    an = ((int)p[6] << 8) | p[7];
    if (qd < 1)
        return -1;
    for (i = 0; i < qd; i++) {
        if (rc_read_name(p, len, off, name, sizeof name, &next) < 0)
            return -1;
        if (i == 0 && !rc_eq_ci(name, qname))
            return -1;
        off = next + 4;
        if (off > len)
            return -1;
    }
    for (i = 0; i < an; i++) {
        int type, rrlen;

        if (rc_read_name(p, len, off, name, sizeof name, &next) < 0)
            return -1;
        off = next;
        if (off + 10 > len)
            return -1;
        type = ((int)p[off] << 8) | p[off + 1];
        rrlen = ((int)p[off + 8] << 8) | p[off + 9];
        off += 10;
        if (off + rrlen > len)
            return -1;
        if (type == 1 && rrlen == 4) {
            *out = ((ip4_addr)p[off] << 24) | ((ip4_addr)p[off + 1] << 16) |
                   ((ip4_addr)p[off + 2] << 8) | (ip4_addr)p[off + 3];
            return 0;
        }
        off += rrlen;
    }
    return -1;
}

/* Compact A-query builder for the resolver's own path. Produces exactly the
 * bytes dns_build_query() produces for a valid name (the host test compares
 * them byte-for-byte), without linking the full encoder's helpers. Returns the
 * message length or -1. */
static MAUX_NOINLINE int rc_dns_build_a(const char *name, unsigned id,
                                        unsigned char *out, int cap)
{
    int n = 12, total = 0;
    const char *p = name;

    if (!name || !*name || name[0] == '.' || cap < 16)
        return -1;
    out[0] = (unsigned char)(id >> 8);
    out[1] = (unsigned char)id;
    out[2] = 0x01;
    out[3] = 0;
    out[4] = 0; out[5] = 1;
    out[6] = 0; out[7] = 0;
    out[8] = 0; out[9] = 0;
    out[10] = 0; out[11] = 0;
    while (*p) {
        const char *dot = p;
        int len = 0;

        while (*dot && *dot != '.') {
            dot++;
            len++;
        }
        if (len == 0 || len > 63 || n + 1 + len + 5 > cap || total + len + 1 > 253)
            return -1;
        out[n++] = (unsigned char)len;
        while (p < dot)
            out[n++] = (unsigned char)*p++;
        total += len + 1;
        if (*p == '.') {
            p++;
            if (!*p)
                return -1;              /* a trailing dot */
        }
    }
    out[n++] = 0;
    out[n++] = 0; out[n++] = 1;         /* QTYPE  A */
    out[n++] = 0; out[n++] = 1;         /* QCLASS IN */
    return n;
}

/* ---- text form of an address ---- */

#endif /* MAUX_RESOLVE_CORE_H */

/* dns_core.h -- pure-C RFC 1035 A-record query/reply codec for nslookup (A2-663).
 *
 * No SDK calls: the host tests build queries and decode captured/synthetic
 * replies byte-for-byte. Name decompression (the 0xC0 pointer form) is followed
 * with an explicit hop budget and every offset is bounds-checked before it is
 * read, so a malformed or hostile packet fails cleanly instead of running off
 * the end or looping.
 */
#ifndef MAUX_NETD_DNS_CORE_H
#define MAUX_NETD_DNS_CORE_H

#include <stdio.h>
#include <string.h>

#include "ipv4_core.h"     /* ip4_addr (self-contained: a caller may include only this) */

#define DNS_MAX_NAME   128
#define DNS_MAX_ADDRS  8
#define DNS_MAX_PTR_HOPS 16

/* Encode "a.b.c" as labels, rejecting empty labels, labels > 63 bytes and a
 * total name longer than 253. Returns the bytes written, or -1. */
static inline int dns_encode_name(const char *name, unsigned char *out, int cap)
{
    int n = 0, total = 0;

    if (!name || !*name || name[0] == '.')
        return -1;
    while (*name) {
        const char *dot = strchr(name, '.');
        int len = dot ? (int)(dot - name) : (int)strlen(name);
        if (len == 0 || len > 63)
            return -1;                  /* an empty or over-long label */
        if (n + 1 + len > cap)
            return -1;
        out[n++] = (unsigned char)len;
        memcpy(out + n, name, (size_t)len);
        n += len;
        total += len + 1;
        if (total > 253)
            return -1;
        if (!dot)
            break;
        name = dot + 1;
        if (!*name)
            return -1;                  /* a trailing dot is not accepted here */
    }
    if (n + 1 > cap)
        return -1;
    out[n++] = 0;                       /* the root label */
    return n;
}

/* Read a (possibly compressed) name at off. Returns the dotted name length and
 * sets *next to the offset just past the name at `off`, or -1 on a malformed
 * pointer, an over-long name, or too many hops. */
static inline int dns_read_name(const unsigned char *p, int len, int off,
                                char *out, int cap, int *next)
{
    int hops = 0, used = 0, done = 0, first_next = -1;

    if (!out || cap < 2)
        return -1;
    out[0] = '\0';
    while (!done) {
        int l;
        if (off < 0 || off >= len)
            return -1;
        l = p[off];
        if ((l & 0xC0) == 0xC0) {
            int ptr;
            if (off + 1 >= len)
                return -1;
            ptr = ((l & 0x3F) << 8) | p[off + 1];
            if (first_next < 0)
                first_next = off + 2;
            if (++hops > DNS_MAX_PTR_HOPS)
                return -1;
            if (ptr >= len || ptr == off)
                return -1;
            off = ptr;
            continue;
        }
        if ((l & 0xC0) != 0)
            return -1;                  /* the 0x40/0x80 forms are reserved */
        off++;
        if (l == 0) {
            done = 1;
            break;
        }
        if (off + l > len)
            return -1;
        if (used && used < cap)
            out[used++] = '.';
        if (used + l >= cap)
            return -1;
        memcpy(out + used, p + off, (size_t)l);
        used += l;
        off += l;
    }
    out[used] = '\0';
    if (next)
        *next = first_next >= 0 ? first_next : off;
    return used;
}

/* Build a standard recursive A-record query. Returns the message length. */
static inline int dns_build_query(const char *name, unsigned id,
                                  unsigned char *out, int cap)
{
    int n = 12, q;

    if (cap < 12 + 4 + 4)
        return -1;
    out[0] = (unsigned char)(id >> 8);
    out[1] = (unsigned char)id;
    out[2] = 0x01;                      /* RD: recursion desired */
    out[3] = 0x00;
    out[4] = 0; out[5] = 1;             /* QDCOUNT = 1 */
    out[6] = 0; out[7] = 0;             /* ANCOUNT = 0 */
    out[8] = 0; out[9] = 0;             /* NSCOUNT = 0 */
    out[10] = 0; out[11] = 0;           /* ARCOUNT = 0 */
    q = dns_encode_name(name, out + n, cap - n);
    if (q < 0)
        return -1;
    n += q;
    if (n + 4 > cap)
        return -1;
    out[n++] = 0; out[n++] = 1;         /* QTYPE  = A */
    out[n++] = 0; out[n++] = 1;         /* QCLASS = IN */
    return n;
}

typedef struct {
    unsigned id;
    int qr, opcode, rcode, tc;
    int ancount, naddrs;
    ip4_addr addrs[DNS_MAX_ADDRS];
    char cname[DNS_MAX_NAME];
    char qname[DNS_MAX_NAME];
} dns_reply;

/* Decode a reply. Returns 0 when the message is a well-formed reply (rcode
 * still must be checked by the caller), -1 when it is malformed or not a
 * response to our query shape. */
static inline int dns_parse_reply(const unsigned char *p, int len, dns_reply *r)
{
    int qd, an, i, off = 12;
    static const char *dummy;

    (void)dummy;
    if (len < 12)
        return -1;
    memset(r, 0, sizeof *r);
    r->id = (unsigned)(((unsigned)p[0] << 8) | p[1]);
    if (p[2] & 0x80)
        r->qr = 1;
    r->opcode = (p[2] >> 3) & 0x0F;
    r->rcode = p[3] & 0x0F;
    if (p[2] & 0x02)
        r->tc = 1;
    qd = ((int)p[4] << 8) | p[5];
    an = ((int)p[6] << 8) | p[7];
    r->ancount = an;
    if (!r->qr || r->opcode != 0)
        return -1;
    for (i = 0; i < qd; i++) {           /* skip the question section */
        int next;
        if (dns_read_name(p, len, off, r->qname, sizeof r->qname, &next) < 0)
            return -1;
        off = next + 4;
        if (off > len)
            return -1;
    }
    for (i = 0; i < an && off + 10 <= len; i++) {
        int type, rrlen;
        unsigned char *addrbase = 0;
        int next;
        if (dns_read_name(p, len, off, r->cname, sizeof r->cname, &next) < 0)
            return -1;
        off = next;
        if (off + 10 > len)
            return -1;
        type = ((int)p[off] << 8) | p[off + 1];
        rrlen = ((int)p[off + 8] << 8) | p[off + 9];
        off += 10;
        if (off + rrlen > len)
            return -1;
        if (type == 1 && rrlen == 4) {   /* A */
            if (r->naddrs < DNS_MAX_ADDRS) {
                ip4_addr a = ((ip4_addr)p[off] << 24) | ((ip4_addr)p[off + 1] << 16) |
                             ((ip4_addr)p[off + 2] << 8) | (ip4_addr)p[off + 3];
                r->addrs[r->naddrs++] = a;
            }
        } else if (type == 5) {          /* CNAME: keep the last one we saw */
            (void)dns_read_name(p, len, off, r->cname, sizeof r->cname, 0);
        } else if (type == 28 || type == 16) {
            /* AAAA/TXT: skipped, but the name was still validated above */
        }
        (void)addrbase;
        off += rrlen;
    }
    return 0;
}

#endif /* MAUX_NETD_DNS_CORE_H */

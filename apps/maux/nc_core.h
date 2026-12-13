/* nc_core.h -- pure C for nc(1)'s argument handling (A2-648). */
#ifndef NC_CORE_H
#define NC_CORE_H

/* A TCP port: decimal, 1..65535. 1 ok, 0 not. */
static inline int nc_port(const char *s, unsigned *out)
{
    unsigned long v = 0;                /* int is 16 bits on the target: 99999 wrapped */
    unsigned n = 0;

    if (!s || !*s)
        return 0;
    for (; *s; ++s, ++n) {
        if (*s < '0' || *s > '9' || n > 4)
            return 0;
        v = v * 10u + (unsigned)(*s - '0');
    }
    if (v == 0 || v > 65535ul)
        return 0;
    *out = (unsigned)v;
    return 1;
}

/* A host that can go after a scheme: a name, IPv4 literal or [IPv6] literal.
 * Deliberately permissive; the gateway fails closed on anything malformed. */
static inline int nc_host_ok(const char *s)
{
    unsigned n = 0;

    if (!s || !*s)
        return 0;
    for (; *s; ++s) {
        char c = *s;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':' ||
              c == '[' || c == ']'))
            return 0;
        if (++n > 255u)
            return 0;
    }
    return 1;
}

/* "tcp://host:port" (the net_open form the SDK documents). Fails closed with
 * -1 rather than truncating: a half-written address must never be dialled.
 * 0 ok, -1 bad or too small a buffer. */
static inline int nc_spec(char *out, unsigned cap, const char *host, unsigned port, int udp)
{
    const char *scheme = udp ? "udp://" : "tcp://";
    char d[6];
    unsigned sl = 0, hl = 0, dl = 0, need, i, len = 0, v = port;

    while (scheme[sl])
        ++sl;
    while (host[hl])
        ++hl;
    do {
        d[dl++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v && dl < sizeof d);
    if (v)
        return -1;              /* port needs more digits than fit: refuse */
    need = sl + hl + 1u + dl;
    if (cap == 0 || need + 1u > cap)
        return -1;
    for (i = 0; i < sl; ++i)
        out[len++] = scheme[i];
    for (i = 0; i < hl; ++i)
        out[len++] = host[i];
    out[len++] = ':';
    while (dl)
        out[len++] = d[--dl];
    out[len] = '\0';
    return 0;
}

#endif

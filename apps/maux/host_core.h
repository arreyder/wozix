/* host_core.h -- pure-C core for host(1) (A2-652).
 *
 * Two parsers that produce the same canonical shape: a flat buffer of
 * NUL-separated addresses ("addr0\0addr1\0"), each entry NUL-terminated, and
 * a returned count. No maux SDK calls here, so gcc compiles and tests exactly
 * what the target builds (`gcc -std=c99 -Wall -Wextra -Werror`).
 */
#ifndef HOST_CORE_H
#define HOST_CORE_H

#include <string.h>

#define HC_MAX_ADDR   64    /* longest single address kept (an IPv6 literal fits) */
#define HC_MAX_ADDRS  8     /* addresses kept per lookup */
#define HC_OUT_BYTES  ((HC_MAX_ADDR + 1u) * HC_MAX_ADDRS)
#define HC_HOSTS_PATH "/etc/hosts"
#define HC_HOSTS_MAX  2048  /* /etc/hosts read cap (a BSS buffer on the target) */

static inline int hc_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* Host names are case-insensitive; compare without touching the inputs. */
static inline int hc_eq_ci(const char *a, unsigned int alen, const char *b, unsigned int blen)
{
    unsigned int i;
    if (alen != blen)
        return 0;
    for (i = 0; i < alen; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y)
            return 0;
    }
    return 1;
}

/* Store one address token. Returns 1 when stored; 0 when it is empty, longer
 * than an address slot, or will not fit the remaining output. */
static inline int hc_put(char *out, unsigned int cap, unsigned int *used,
                         const char *a, unsigned int alen)
{
    unsigned int i;
    if (alen == 0 || alen >= HC_MAX_ADDR)
        return 0;
    if (*used + alen + 1u > cap)
        return 0;
    for (i = 0; i < alen; i++)
        out[*used + i] = a[i];
    out[*used + alen] = '\0';
    *used += alen + 1u;
    return 1;
}

/* Split a NUL-separated address list (the gateway reply body the SDK copies,
 * or net_resolve's own output). Empty runs are dropped, a final entry without
 * a trailing NUL is accepted, and the list stops cleanly when out is full. */
static inline int hc_addrs_split(const char *reply, unsigned int len,
                                 char *out, unsigned int cap)
{
    unsigned int i = 0, used = 0;
    int n = 0;

    while (i < len) {
        unsigned int s = i;
        while (i < len && reply[i] != '\0')
            i++;
        if (i > s && n < HC_MAX_ADDRS && hc_put(out, cap, &used, reply + s, i - s))
            n++;
        if (i < len)
            i++;               /* skip the separator */
    }
    return n;
}

/* Look name up in /etc/hosts text. Each line is "address name [name...]";
 * '#' starts a comment, blank lines are skipped, fields are separated by
 * spaces/tabs, and a trailing CR (CRLF file) is ignored. Returns the number of
 * matching addresses written to out (0 = the name is not present). */
static inline int hc_hosts_lookup(const char *text, unsigned int len, const char *name,
                                  char *out, unsigned int cap)
{
    unsigned int nl = (unsigned int)strlen(name);
    unsigned int i = 0, used = 0;
    int n = 0;

    while (i < len) {
        unsigned int addrS, addrE;
        int matched = 0;

        while (i < len && (text[i] == ' ' || text[i] == '\t' ||
                           text[i] == '\r' || text[i] == '\n'))
            i++;
        if (i >= len)
            break;
        if (text[i] == '#') {
            while (i < len && text[i] != '\n')
                i++;
            continue;
        }
        addrS = i;
        while (i < len && !hc_space(text[i]) && text[i] != '\n')
            i++;
        addrE = i;
        while (i < len) {                       /* the names on this line */
            unsigned int s;
            while (i < len && hc_space(text[i]))
                i++;
            if (i >= len || text[i] == '\n')
                break;
            if (text[i] == '#') {
                while (i < len && text[i] != '\n')
                    i++;
                break;
            }
            s = i;
            while (i < len && !hc_space(text[i]) && text[i] != '\n')
                i++;
            if (hc_eq_ci(text + s, i - s, name, nl))
                matched = 1;
        }
        if (matched && n < HC_MAX_ADDRS && hc_put(out, cap, &used, text + addrS, addrE - addrS))
            n++;
        if (i < len && text[i] == '\n')
            i++;
    }
    return n;
}

#endif /* HOST_CORE_H */

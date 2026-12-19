/* ipv4_text.h -- dotted-quad parse/format without the netd IPC header
 * (A2-1374). Pure C, no allocation, deterministic; the resolver and route
 * cores share exactly one implementation.
 *
 * Deliberately 16-bit arithmetic in the parser and constant shifts in the
 * formatter: LLVM-MOS expands 32-bit multiply and variable shifts into
 * libcalls, and one inline libcall per call site is what bloated the first
 * draft of this header (A2-1374, seen in the route.bin link).
 */
#ifndef MAUX_IPV4_TEXT_H
#define MAUX_IPV4_TEXT_H

#include "../../../os/maux/netd/ipv4_core.h"

/* On big-compiler paths, a repeated inline libc-sized helper is a size
 * hazard under LLVM-MOS LTO; the core keeps its hot helpers out of line. */
#if defined(__GNUC__) || defined(__clang__)
#define MAUX_NOINLINE __attribute__((unused, noinline))
#else
#define MAUX_NOINLINE
#endif

/* Exact dotted-quad parse (1-3 digits an octet) into host-order. Returns 1, or
 * 0 for anything else. */
static MAUX_NOINLINE int ip4t_parse(const char *s, ip4_addr *out)
{
    unsigned parts[4];
    int i, n = 0;

    if (!s)
        return 0;
    for (i = 0; i < 4; i++) {
        unsigned v = 0;
        int digits = 0;

        while (*s >= '0' && *s <= '9') {
            if (++digits > 3)
                return 0;
            v = v * 10u + (unsigned)(*s - '0');
            if (v > 255u)
                return 0;
            s++;
        }
        if (digits == 0)
            return 0;
        parts[n++] = v;
        if (i < 3) {
            if (*s != '.')
                return 0;
            s++;
        }
    }
    if (*s != '\0')
        return 0;
    {
        unsigned char b0 = (unsigned char)parts[0];
        unsigned char b1 = (unsigned char)parts[1];
        unsigned char b2 = (unsigned char)parts[2];
        unsigned char b3 = (unsigned char)parts[3];
        *out = ((ip4_addr)b0 << 24) | ((ip4_addr)b1 << 16) |
               ((ip4_addr)b2 << 8) | (ip4_addr)b3;
    }
    return 1;
}

/* Format into cap bytes; returns the length, or 0 when cap < 16. */
static MAUX_NOINLINE int ip4t_format(ip4_addr a, char *out, int cap)
{
    unsigned char b[4];
    int i, used = 0;

    if (cap < 16)
        return 0;
    b[0] = (unsigned char)(a >> 24);
    b[1] = (unsigned char)(a >> 16);
    b[2] = (unsigned char)(a >> 8);
    b[3] = (unsigned char)a;
    for (i = 0; i < 4; i++) {
        unsigned part = b[i];
        if (i)
            out[used++] = '.';
        if (part >= 100)
            out[used++] = (char)('0' + part / 100);
        if (part >= 10)
            out[used++] = (char)('0' + (part / 10) % 10);
        out[used++] = (char)('0' + part % 10);
    }
    out[used] = '\0';
    return used;
}

static inline void ip4t_bytes(ip4_addr a, unsigned char out[4])
{
    out[0] = (unsigned char)(a >> 24);
    out[1] = (unsigned char)(a >> 16);
    out[2] = (unsigned char)(a >> 8);
    out[3] = (unsigned char)a;
}

#endif /* MAUX_IPV4_TEXT_H */

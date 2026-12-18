/* hostname_core.h -- pure C for hostname(1) (A2-648). Host-testable: the
 * validation and the file-body trim are the parts worth asserting. */
#ifndef HOSTNAME_CORE_H
#define HOSTNAME_CORE_H

#define HN_MAX 63
#ifndef HN_PATH
#define HN_PATH "/etc/hostname"      /* overridable for host tests */
#endif
#define HN_FALLBACK "apple2e"

/* An RFC 1123 label: 1..63 bytes of [A-Za-z0-9-], not starting or ending
 * with '-'. 1 valid, 0 not. */
static inline int hn_valid(const char *s)
{
    unsigned n = 0;

    if (!s || !*s || s[0] == '-')
        return 0;
    for (; *s; ++s) {
        char c = *s;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-'))
            return 0;
        if (++n > HN_MAX)
            return 0;
    }
    return s[-1] != '-';
}

/* Take the first whitespace-delimited token of a file body, stripping CR/LF.
 * Returns the length written (0 when there is nothing usable). */
static inline unsigned hn_trim(const char *in, unsigned inlen, char *out, unsigned cap)
{
    unsigned i = 0, o = 0;

    if (!out || cap == 0)
        return 0;
    while (i < inlen && (in[i] == ' ' || in[i] == '\t' || in[i] == '\n' || in[i] == '\r'))
        ++i;
    while (i < inlen && o + 1u < cap) {
        char c = in[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            break;
        out[o++] = c;
        ++i;
    }
    out[o] = '\0';
    return o;
}

#endif

/* gopher_core.h -- RFC 1436 menu parsing and text helpers (A2-674). Pure C:
 * nothing is allocated and every function writes into the caller's buffer, so
 * the host test checks the exact fields and bytes the Apple sees and sends.
 * No <stdio.h>: the tools on the target use tinyfmt.h and net_write instead.
 */
#ifndef GOPHER_CORE_H
#define GOPHER_CORE_H

#include <string.h>

#define GOPHER_DISPLAY_MAX 96
#define GOPHER_SEL_MAX     256
#define GOPHER_HOST_MAX    64
#define GOPHER_PORT_DEF    70

struct gopher_item {
    char type;                          /* menu type byte, e.g. '1', '0', 'i' */
    char display[GOPHER_DISPLAY_MAX];   /* the human label */
    char selector[GOPHER_SEL_MAX];      /* the opaque selector */
    char host[GOPHER_HOST_MAX];         /* the item's server */
    unsigned port;                      /* the item's port (70 when absent) */
};

/* A2-1614: build the "tcp://host:port" spec gp_connect opens. `host_literal`
 * (may be NULL) is consulted with the host first: 0 = it wrote the transport
 * host into `lit` (a dotted literal copied unchanged, or a name resolved over
 * the chip), -1 = the name did not resolve. The spec is built either way; on
 * -1 it keeps the original name, so net.c's gateway fallback can still resolve
 * it. Returns 0, -1 when the spec will not fit, or -2 when the name was not
 * placed (the caller can say so before the fallback). Pure C: the gopher host
 * test drives it with a scripted callback. */
static int gopher_spec(const char *host, unsigned port,
                       int (*host_literal)(const char *, char *, unsigned),
                       char *spec, unsigned cap)
{
    char lit[20];
    const char *use = host;
    unsigned pv = port ? port : GOPHER_PORT_DEF;
    unsigned o = 0, i, n;
    char digits[6];
    int nd = 0, placed = 1;

    if (!host || !*host || !spec || cap < 12)
        return -1;
    if (host_literal) {
        if (host_literal(host, lit, sizeof lit) == 0) {
            n = (unsigned)strlen(lit);
            if (n == 0 || n >= sizeof lit)
                return -1;              /* a backend handed back junk */
            use = lit;
        } else {
            placed = 0;
        }
    }
    n = (unsigned)strlen(use);
    if (6u + n + 1u + 5u + 1u > cap)     /* "tcp://" + host + ":" + <=5 + NUL */
        return -1;
    for (i = 0; "tcp://"[i]; i++)
        spec[o++] = "tcp://"[i];
    for (i = 0; use[i]; i++)
        spec[o++] = use[i];
    spec[o++] = ':';
    do {
        digits[nd++] = (char)('0' + (pv % 10u));
        pv /= 10u;
    } while (pv);
    while (nd > 0)
        spec[o++] = digits[--nd];
    spec[o] = '\0';
    return placed ? 0 : -2;
}

/* Advance *i past the next newline, so a rejected line cannot stall a loop. */
static void gopher_skip_line(const char *buf, int len, int *i)
{
    while (*i < len && buf[*i] != '\n')
        ++*i;
    if (*i < len)
        ++*i;
}

/* One TAB-terminated field into out (NUL-terminated, truncated to cap-1).
 * Advances *i past the field and the TAB that ended it; *more is set when a
 * TAB followed, i.e. another field is present. Returns the stored length. */
static int gopher_field(const char *buf, int len, int *i, char *out, int cap, int *more)
{
    int n = 0;

    while (*i < len && buf[*i] != '\t' && buf[*i] != '\r' && buf[*i] != '\n') {
        if (n + 1 < cap)
            out[n++] = buf[*i];
        ++*i;
    }
    out[n] = '\0';
    *more = (*i < len && buf[*i] == '\t');
    if (*more)
        ++*i;                           /* consume the TAB */
    return n;
}

/* Parse the menu line starting at buf[*pos].
 *   1  a line was parsed into it; *pos now points past its newline
 *   0  the end of the buffer was reached (blank lines are skipped)
 *  -1  a malformed line (fewer than three fields); *pos advanced past it
 * The type is always the first byte; a missing port field defaults to 70. */
int gopher_parse_line(const char *buf, int len, int *pos, struct gopher_item *it)
{
    int i, more;

    if (!buf || !pos || !it || len < 0)
        return -1;
    i = *pos;
    while (i < len && (buf[i] == '\r' || buf[i] == '\n'))
        i++;                            /* skip blank separators */
    if (i >= len) {
        *pos = len;
        return 0;
    }
    memset(it, 0, sizeof *it);
    it->port = GOPHER_PORT_DEF;
    it->type = buf[i++];
    (void)gopher_field(buf, len, &i, it->display, (int)sizeof it->display, &more);
    if (!more) {
        gopher_skip_line(buf, len, &i);
        *pos = i;
        return -1;                      /* the display was not TAB-terminated */
    }
    (void)gopher_field(buf, len, &i, it->selector, (int)sizeof it->selector, &more);
    if (!more) {
        gopher_skip_line(buf, len, &i);
        *pos = i;
        return -1;                      /* the selector was not TAB-terminated */
    }
    (void)gopher_field(buf, len, &i, it->host, (int)sizeof it->host, &more);
    if (more) {
        unsigned long p = 0;
        int digits = 0;
        while (i < len && buf[i] >= '0' && buf[i] <= '9') {
            p = p * 10UL + (unsigned long)(buf[i] - '0');
            if (p > 65535UL)
                p = 65535UL;
            i++;
            digits++;
        }
        if (digits && p > 0)
            it->port = (unsigned)p;
    }
    gopher_skip_line(buf, len, &i);     /* consume the rest of the line */
    *pos = i;
    return 1;
}

/* The 4-column type badge the interactive client shows. */
const char *gopher_badge(char type)
{
    switch (type) {
    case '1': return "[DIR]";
    case '0': return "[TXT]";
    case 'i': return "[INF]";
    case '7': return "[QRY]";
    case '2': return "[CSO]";
    case '3': return "[ERR]";
    case 'h': return "[HTM]";
    case 'g': return "[IMG]";
    default:  return "[UNK]";           /* '9', binary, unknown */
    }
}

/* Copy one text line, ending at CR/LF, with a UTF-8 -> ASCII safe fallback:
 * bytes >= 0x80 and other non-printing bytes become '?', TAB becomes a space.
 * Returns the stored length, or -1 when it does not fit in cap bytes. */
int gopher_ascii_line(const char *in, int n, char *out, int cap)
{
    int i, o = 0;

    if (!in || !out || cap < 1)
        return -1;
    for (i = 0; i < n && in[i] != '\r' && in[i] != '\n'; i++) {
        unsigned char c = (unsigned char)in[i];
        if (o + 1 >= cap)
            return -1;
        if (c == '\t')
            out[o++] = ' ';
        else if (c < 0x20 || c == 0x7f || c >= 0x80)
            out[o++] = '?';             /* ASCII-safe, one byte per input byte */
        else
            out[o++] = (char)c;
    }
    out[o] = '\0';
    return o;
}

/* True when a selector is safe for the server to resolve: non-empty, no ".."
 * component, no "//", and no control bytes. A leading '/' is allowed and is
 * stripped by the caller. This is the traversal guard gopherd uses. */
int gopher_path_ok(const char *sel)
{
    int i, prev_slash = 0;

    if (!sel || !sel[0])
        return 0;
    for (i = 0; sel[i]; i++) {
        unsigned char c = (unsigned char)sel[i];
        if (c < 0x20 || c == 0x7f)
            return 0;
        if (c == '/' && prev_slash)
            return 0;                   /* "//" */
        if (sel[i] == '.' && sel[i + 1] == '.' &&
            (i == 0 || sel[i - 1] == '/') && (sel[i + 2] == '\0' || sel[i + 2] == '/'))
            return 0;                   /* a ".." path component */
        prev_slash = (c == '/');
    }
    return 1;
}

/* Format one menu line: "<type><display>\t<selector>\t<host>\t<port>\r\n".
 * Returns the length, or -1 when it does not fit. No stdio. */
int gopher_menu_line(char type, const char *display, const char *sel,
                     const char *host, unsigned port, char *out, int cap)
{
    int o = 0;
    unsigned pv = port ? port : GOPHER_PORT_DEF;
    char digits[6];
    int nd = 0;

    if (!display || !sel || !host || !out || cap < 8)
        return -1;
    if (o + 1 >= cap) return -1;
    out[o++] = type ? type : '0';
#define GP_STR(s) do { const char *q_ = (s); while (*q_) { if (o + 1 >= cap) return -1; out[o++] = *q_++; } } while (0)
    GP_STR(display);
    { char t = '\t'; if (o + 1 >= cap) return -1; out[o++] = t; }
    GP_STR(sel);
    { char t = '\t'; if (o + 1 >= cap) return -1; out[o++] = t; }
    GP_STR(host);
    { char t = '\t'; if (o + 1 >= cap) return -1; out[o++] = t; }
    do { digits[nd++] = (char)('0' + (pv % 10u)); pv /= 10u; } while (pv && nd < (int)sizeof digits);
    while (nd > 0) {
        if (o + 1 >= cap) return -1;
        out[o++] = digits[--nd];
    }
    if (o + 2 > cap) return -1;
    out[o++] = '\r';
    out[o++] = '\n';
    out[o] = '\0';
    return o;
#undef GP_STR
}

#endif /* GOPHER_CORE_H */

/* inetd_conf.h -- pure C99 parser for maux /etc/inetd.conf (M6 inetd/telnetd).
 *
 * Format: <port> <proto> <program> [arg1 ...]  (e.g. "23 tcp /bin/telnetd").
 * Blank lines and '#' comments (full-line or inline) are ignored and
 * surrounding whitespace is trimmed. Only "tcp" is accepted and the program
 * must be an absolute path. Fixed bounds keep the guest tables static.
 *
 * A2-1246: a file written from an Apple II (echo redirected, or a text
 * editor) may carry the high bit on every byte and may end lines with CR,
 * LF or CRLF. inetd_parse masks each byte with 0x7F while it scans, so a
 * high-bit space stays whitespace, a high-bit '#' still comments, a
 * high-bit digit still parses as a port, and a high-bit CR/LF still ends
 * the line (a lone CR is a line end like any LF).
 *
 * Zero maux-only headers: compiles under host gcc -std=c99 -Wall -Wextra
 * -Werror and under llvm-mos, so it is unit-tested on Linux
 * (inetd_conf_host_test.c) and shipped unchanged on the 6502.
 */
#ifndef MAUX_INETD_CONF_H
#define MAUX_INETD_CONF_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INETD_MAX_SERVICES 4
#define INETD_MAX_ARGS     4
#define INETD_ARG_MAX      32
#define INETD_PROG_MAX     64
#define INETD_LINE_MAX     200
/* A2-1492: whole-file read buffer for main(). The shipped /etc/inetd.conf
 * is 1538 B (mostly comments) with the service line past byte 1200, so
 * the old INETD_LINE_MAX * (INETD_MAX_SERVICES + 2) = 1200 B window cut
 * the file before the service and inetd exited "has no services". */
#define INETD_CONF_TEXT_MAX 4096

struct inetd_service {
    unsigned port;                      /* int is 16 bits on the target (A2-992) */
    char proto[8];
    char prog[INETD_PROG_MAX];
    char args[INETD_MAX_ARGS][INETD_ARG_MAX];   /* args[0] == prog */
    int  nargs;
};

struct inetd_conf {
    struct inetd_service svc[INETD_MAX_SERVICES];
    int n;
};

static char *inetd_trim(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t')
        ++s;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        *--e = '\0';
    return s;
}

static int inetd_proto_ok(const char *p)
{
    /* only tcp, case-insensitive */
    return (p[0] == 't' || p[0] == 'T') && (p[1] == 'c' || p[1] == 'C') &&
           (p[2] == 'p' || p[2] == 'P') && p[3] == '\0';
}

/* Parse text into *cfg. Returns 0, or -1 with *err (if non-NULL) set to a
 * short reason. */
static int inetd_parse(const char *text, struct inetd_conf *cfg, const char **err)
{
    const char *p = text;
    struct inetd_service *s;
    int i, j;

    cfg->n = 0;
    while (*p) {
        char line[INETD_LINE_MAX];
        char *hash, *tok[16], *q;
        size_t len = 0;
        int nt = 0;

        /* A2-1246: copy the line while masking the high bit and stopping
         * at a masked CR or LF, so every terminator forms (CR, LF, CRLF,
         * high-bit or not) ends exactly one line. */
        while (*p) {
            unsigned ch = (unsigned char)*p & 0x7Fu;
            if (ch == '\n' || ch == '\r')
                break;
            if (len >= sizeof line - 1) {
                if (err) *err = "line too long";
                return -1;
            }
            line[len++] = (char)ch;
            ++p;
        }
        line[len] = '\0';
        if (*p) {
            unsigned ch = (unsigned char)*p & 0x7Fu;
            ++p;
            if (ch == '\r' && *p && ((unsigned char)*p & 0x7Fu) == '\n')
                ++p;
        }

        hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        q = inetd_trim(line);
        if (!*q)
            continue;

        while (*q && nt < (int)(sizeof tok / sizeof tok[0])) {
            while (*q == ' ' || *q == '\t')
                ++q;
            if (!*q)
                break;
            tok[nt++] = q;
            while (*q && *q != ' ' && *q != '\t')
                ++q;
            if (*q)
                *q++ = '\0';
        }
        if (*q) {                            /* more than we can hold */
            if (err) *err = "too many fields";
            return -1;
        }
        if (nt < 3) {
            if (err) *err = "need <port> <proto> <program>";
            return -1;
        }
        if (nt - 2 > INETD_MAX_ARGS) {
            if (err) *err = "too many args";
            return -1;
        }
        if (cfg->n >= INETD_MAX_SERVICES) {
            if (err) *err = "too many services";
            return -1;
        }
        if (!inetd_proto_ok(tok[1])) {
            if (err) *err = "unsupported proto (only tcp)";
            return -1;
        }
        if (tok[2][0] != '/') {
            if (err) *err = "program must be an absolute path";
            return -1;
        }
        {
            /* A2-3525: decimal port without strtol (no stdlib/stdio/malloc
             * chain in the inetd image). */
            const char *dp = tok[0];
            unsigned port = 0;
            unsigned digits = 0;
            if (!*dp) {
                if (err) *err = "bad port";
                return -1;
            }
            while (*dp) {
                unsigned digit;

                if (*dp < '0' || *dp > '9' || ++digits > 5) {
                    if (err) *err = "bad port";
                    return -1;
                }
                digit = (unsigned)(*dp - '0');
                /* 16-bit unsigned cannot hold 65536..: range-check before
                 * multiplying so 65536/65559 are rejected, not wrapped. */
                if (port > 6553u || (port == 6553u && digit > 5u)) {
                    if (err) *err = "bad port";
                    return -1;
                }
                port = port * 10u + digit;
                ++dp;
            }
            if (port < 1u) {
                if (err) *err = "bad port";
                return -1;
            }
            for (i = 0; i < cfg->n; ++i)
                if (cfg->svc[i].port == port) {
                    if (err) *err = "duplicate port";
                    return -1;
                }
            s = &cfg->svc[cfg->n];
            s->port = (unsigned)port;
            strcpy(s->proto, "tcp");
            if (strlen(tok[2]) >= INETD_PROG_MAX) {
                if (err) *err = "program path too long";
                return -1;
            }
            strcpy(s->prog, tok[2]);
            s->nargs = nt - 2;               /* includes argv[0] == prog */
            for (j = 0; j < s->nargs; ++j) {
                if (strlen(tok[j + 2]) >= INETD_ARG_MAX) {
                    if (err) *err = "arg too long";
                    return -1;
                }
                strcpy(s->args[j], tok[j + 2]);
            }
            cfg->n++;
        }
    }
    return 0;
}

#endif /* MAUX_INETD_CONF_H */

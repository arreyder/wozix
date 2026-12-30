/* telnet_iac.h -- pure C99 RFC 854 Telnet IAC engine + target parser.
 *
 * Zero maux-only headers: compiles under host gcc -std=c99 -Wall -Wextra
 * -Werror and under llvm-mos/mos-sim, so the whole protocol is unit-tested
 * on Linux (telnet_host_test.c) and shipped unchanged on the 6502.
 */
#ifndef MAUX_TELNET_IAC_H
#define MAUX_TELNET_IAC_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Telnet control codes (RFC 854 / 855 / 857). */
#define TEL_SE    240
#define TEL_NOP   241
#define TEL_BRK   243
#define TEL_SB    250
#define TEL_WILL  251
#define TEL_WONT  252
#define TEL_DO    253
#define TEL_DONT  254
#define TEL_IAC   255

/* Server options we understand. */
#define TEL_OPT_ECHO 1
#define TEL_OPT_SGA  3

/* Streaming parser states (TELST_* so they never collide with the codes). */
enum {
    TELST_DATA = 0,
    TELST_IAC,
    TELST_WILL,
    TELST_WONT,
    TELST_DO,
    TELST_DONT,
    TELST_SB,
    TELST_SB_IAC,
    TELST_CR
};

struct tel_iac {
    int state;
    int remote_echo;        /* server agreed to echo (WILL ECHO) */
};

static void tel_iac_init(struct tel_iac *s)
{
    s->state = TELST_DATA;
    s->remote_echo = 0;
}

/* Feed one received byte. Writes up to 2 display bytes to out[] (*out_len)
 * and up to 3 reply bytes to rpy[] (*rpy_len), both 0 when there is nothing.
 * Handles IAC IAC, WILL/WONT/DO/DONT negotiation, SB..IAC SE skipping (with
 * embedded IAC IAC), and CR NUL -> CR / CR LF -> LF. */
static void tel_iac_feed(struct tel_iac *s, unsigned char c,
                         unsigned char *out, unsigned *out_len,
                         unsigned char *rpy, unsigned *rpy_len)
{
    *out_len = 0;
    *rpy_len = 0;
    switch (s->state) {
    case TELST_DATA:
        if (c == TEL_IAC) {
            s->state = TELST_IAC;
            return;
        }
        if (c == '\r') {
            s->state = TELST_CR;
            return;
        }
        out[0] = c;
        *out_len = 1;
        return;
    case TELST_CR: {
        unsigned char o2[2], r2[3];
        unsigned ol2 = 0, rl2 = 0;
        s->state = TELST_DATA;
        if (c == 0) {                       /* CR NUL -> CR */
            out[0] = '\r';
            *out_len = 1;
            return;
        }
        if (c == '\n') {                    /* CR LF -> LF */
            out[0] = '\n';
            *out_len = 1;
            return;
        }
        /* bare CR then reprocess c from DATA (depth <= 2) */
        tel_iac_feed(s, c, o2, &ol2, r2, &rl2);
        out[0] = '\r';
        out[1] = ol2 ? o2[0] : 0;
        *out_len = ol2 ? 2 : 1;
        if (rl2) {
            rpy[0] = r2[0];
            rpy[1] = r2[1];
            rpy[2] = r2[2];
            *rpy_len = 3;
        }
        return;
    }
    case TELST_IAC:
        switch (c) {
        case TEL_IAC:                       /* escaped 0xFF -> literal 0xFF */
            out[0] = TEL_IAC;
            *out_len = 1;
            break;
        case TEL_WILL:
            s->state = TELST_WILL;
            return;
        case TEL_WONT:
            s->state = TELST_WONT;
            return;
        case TEL_DO:
            s->state = TELST_DO;
            return;
        case TEL_DONT:
            s->state = TELST_DONT;
            return;
        case TEL_SB:
            s->state = TELST_SB;
            return;
        default:
            break;                          /* other IAC command: ignored */
        }
        s->state = TELST_DATA;
        return;
    case TELST_WILL: {
        s->state = TELST_DATA;
        if (c == TEL_OPT_SGA || c == TEL_OPT_ECHO) {
            rpy[0] = TEL_IAC;               /* IAC DO <opt> */
            rpy[1] = TEL_DO;
            rpy[2] = c;
            *rpy_len = 3;
            if (c == TEL_OPT_ECHO)
                s->remote_echo = 1;
        } else {
            rpy[0] = TEL_IAC;               /* IAC DONT <opt> */
            rpy[1] = TEL_DONT;
            rpy[2] = c;
            *rpy_len = 3;
        }
        return;
    }
    case TELST_WONT:
        s->state = TELST_DATA;
        if (c == TEL_OPT_ECHO)
            s->remote_echo = 0;
        return;                             /* never answer WONT (loop guard) */
    case TELST_DO:
        s->state = TELST_DATA;
        rpy[0] = TEL_IAC;                   /* IAC WONT <opt> */
        rpy[1] = TEL_WONT;
        rpy[2] = c;
        *rpy_len = 3;
        return;
    case TELST_DONT:
        s->state = TELST_DATA;
        return;                             /* never answer DONT (loop guard) */
    case TELST_SB:
        if (c == TEL_IAC)
            s->state = TELST_SB_IAC;
        return;                             /* subnegotiation payload skipped */
    case TELST_SB_IAC:
        s->state = (c == TEL_SE) ? TELST_DATA : TELST_SB;
        return;
    }
}

/* Outgoing escaping: a literal 0xFF becomes IAC IAC. Returns 1 or 2 bytes. */
static unsigned tel_iac_escape(unsigned char c, unsigned char *out)
{
    if (c == TEL_IAC) {
        out[0] = TEL_IAC;
        out[1] = TEL_IAC;
        return 2;
    }
    out[0] = c;
    return 1;
}

/* Local escape-key actions (after Ctrl-]). */
enum {
    TEL_KEY_ESC = 0,    /* Ctrl-] pressed: enter escape state */
    TEL_KEY_DATA,       /* *send is a raw byte to transmit */
    TEL_KEY_QUIT,
    TEL_KEY_BRK,
    TEL_KEY_HELP,
    TEL_KEY_RESUME      /* unknown escape key: resume, send nothing */
};

/* esc = previous byte was Ctrl-]. Returns the action, setting *send for
 * TEL_KEY_DATA. Ctrl-] q=quit, Ctrl-] ^]=literal 0x1D, Ctrl-] b=IAC BRK,
 * Ctrl-] ?/h=help. */
static int tel_escape_key(int esc, unsigned char c, unsigned char *send)
{
    if (!esc) {
        if (c == 0x1D)
            return TEL_KEY_ESC;
        *send = c;
        return TEL_KEY_DATA;
    }
    switch (c) {
    case 'q':
    case 'Q':
        return TEL_KEY_QUIT;
    case 0x1D:
        *send = 0x1D;
        return TEL_KEY_DATA;
    case 'b':
    case 'B':
        return TEL_KEY_BRK;
    case '?':
    case 'h':
    case 'H':
        return TEL_KEY_HELP;
    default:
        return TEL_KEY_RESUME;
    }
}

/* A2-1614: the same parse with the host run through `host_literal` first. The
 * callback returns 0 with `lit` holding the transport host (telnet passes
 * maux_resolve_literal: a dotted literal is copied unchanged with no I/O, a
 * name is resolved over the chip), or -1 when the name cannot be placed. The
 * spec is built either way; -2 reports "the name is not on the chip", so a
 * caller that may use the serial gateway can still open the original target
 * and a caller that may not (no --serial: a getty shares that SSC) exits 3. */
#define TEL_LIT_MAX 20                  /* padded: 15-char dotted quad + NUL */

static int telnet_parse_target_res(const char *hostarg, const char *portarg,
                                   int (*host_literal)(const char *, char *, unsigned),
                                   char *spec, unsigned cap)
{
    char host[128], pbuf[8], lit[TEL_LIT_MAX];
    const char *colon;
    unsigned hlen, i;
    long port = 23;
    int placed = 1;

    if (!hostarg || !*hostarg)
        return -1;
    colon = strrchr(hostarg, ':');
    if (colon) {
        char *end;
        hlen = (unsigned)(colon - hostarg);
        if (colon[1] == '\0' || portarg)
            return -1;
        port = strtol(colon + 1, &end, 10);
        if (*end != '\0' || port < 1 || port > 65535)
            return -1;
    } else {
        hlen = (unsigned)strlen(hostarg);
        if (portarg) {
            char *end;
            port = strtol(portarg, &end, 10);
            if (*end != '\0' || port < 1 || port > 65535)
                return -1;
        }
    }
    if (hlen == 0 || hlen >= sizeof host)
        return -1;
    memcpy(host, hostarg, hlen);
    host[hlen] = '\0';
    for (i = 0; i < hlen; ++i) {
        unsigned char ch = (unsigned char)host[i];
        if (ch <= ' ' || ch == 0x7F)
            return -1;                      /* whitespace or control char */
    }
    if (host_literal) {
        if (host_literal(host, lit, sizeof lit) == 0) {
            unsigned n = (unsigned)strlen(lit);
            if (n == 0 || n >= sizeof host)
                return -1;                  /* a backend handed back junk */
            memcpy(host, lit, n + 1u);
        } else {
            placed = 0;                     /* keep the name for the spec */
        }
    }
    snprintf(pbuf, sizeof pbuf, "%ld", port);
    /* "N:TCP://" + host + ":" + port; host is now the resolved literal when
     * there is one, so measure it after the callback, not with hlen. */
    if (10u + (unsigned)strlen(host) + (unsigned)strlen(pbuf) + 1u > cap)
        return -1;
    snprintf(spec, cap, "N:TCP://%s:%s", host, pbuf);
    return placed ? 0 : -2;
}

static int telnet_parse_target(const char *hostarg, const char *portarg,
                               char *spec, unsigned cap)
{
    return telnet_parse_target_res(hostarg, portarg, 0, spec, cap);
}

#endif /* MAUX_TELNET_IAC_H */

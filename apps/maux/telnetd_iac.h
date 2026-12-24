/* telnetd_iac.h -- pure C99 server-side RFC 854 Telnet IAC filter.
 *
 * Zero maux-only headers: compiles under host gcc -std=c99 -Wall -Wextra
 * -Werror and llvm-mos, so the whole filter is unit-tested on Linux
 * (telnetd_host_test.c) and shipped unchanged on the 6502.
 *
 * Inbound (client -> child shell): IAC stripped/handled (IAC IAC -> 0xFF;
 * DO SGA/ECHO -> WILL once with a loop guard, other DO -> WONT; WILL -> DONT;
 * WONT/DONT silent; SB..IAC SE skipped; BRK/IP -> 0x03 Ctrl-C), CR NUL/CR LF/
 * bare CR -> '\n'. Outbound (child -> client): optional NVT escaping --
 * 0xFF -> IAC IAC and '\n' -> CRLF when telnet_mode; byte-transparent
 * otherwise.
 */
#ifndef MAUX_TELNETD_IAC_H
#define MAUX_TELNETD_IAC_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TD_SE    240
#define TD_BRK   243
#define TD_IP    244
#define TD_SB    250
#define TD_WILL  251
#define TD_WONT  252
#define TD_DO    253
#define TD_DONT  254
#define TD_IAC   255

#define TD_OPT_ECHO 1
#define TD_OPT_SGA  3

enum {
    TDS_DATA = 0,
    TDS_IAC,
    TDS_DO,
    TDS_WILL,
    TDS_WONT,
    TDS_DONT,
    TDS_SB,
    TDS_SB_IAC,
    TDS_CR
};

struct td_iac {
    int state;
    int sga;        /* we have already replied WILL SGA */
    int echo;       /* we have already replied WILL ECHO */
};

static inline void td_init(struct td_iac *s)
{
    s->state = TDS_DATA;
    s->sga = 0;
    s->echo = 0;
}

/* Feed one inbound byte. Writes up to 2 child bytes to out[] (*out_len) and
 * up to 3 reply bytes toward the client to rpy[] (*rpy_len). */
static void td_feed(struct td_iac *s, unsigned char c,
                    unsigned char *out, unsigned *out_len,
                    unsigned char *rpy, unsigned *rpy_len)
{
    *out_len = 0;
    *rpy_len = 0;
    switch (s->state) {
    case TDS_DATA:
        if (c == TD_IAC) {
            s->state = TDS_IAC;
            return;
        }
        if (c == '\r') {
            s->state = TDS_CR;
            return;
        }
        out[0] = c;
        *out_len = 1;
        return;
    case TDS_CR: {
        unsigned char o2[2], r2[3];
        unsigned ol2 = 0, rl2 = 0;
        s->state = TDS_DATA;
        if (c == 0 || c == '\n') {          /* CR NUL / CR LF -> '\n' */
            out[0] = '\n';
            *out_len = 1;
            return;
        }
        out[0] = '\n';                      /* bare CR -> '\n' then reprocess */
        td_feed(s, c, o2, &ol2, r2, &rl2);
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
    case TDS_IAC:
        switch (c) {
        case TD_IAC:                        /* escaped 0xFF -> literal 0xFF */
            out[0] = TD_IAC;
            *out_len = 1;
            break;
        case TD_DO:
            s->state = TDS_DO;
            return;
        case TD_WILL:
            s->state = TDS_WILL;
            return;
        case TD_WONT:
            s->state = TDS_WONT;
            return;
        case TD_DONT:
            s->state = TDS_DONT;
            return;
        case TD_SB:
            s->state = TDS_SB;
            return;
        case TD_BRK:                        /* BRK/IP -> Ctrl-C to the child */
        case TD_IP:
            out[0] = 0x03;
            *out_len = 1;
            break;
        default:
            break;
        }
        s->state = TDS_DATA;
        return;
    case TDS_DO:
        s->state = TDS_DATA;
        if (c == TD_OPT_SGA || c == TD_OPT_ECHO) {
            if ((c == TD_OPT_SGA && !s->sga) || (c == TD_OPT_ECHO && !s->echo)) {
                rpy[0] = TD_IAC;            /* IAC WILL <opt> (once) */
                rpy[1] = TD_WILL;
                rpy[2] = c;
                *rpy_len = 3;
                if (c == TD_OPT_SGA)
                    s->sga = 1;
                else
                    s->echo = 1;
            }
        } else {
            rpy[0] = TD_IAC;                /* IAC WONT <opt> */
            rpy[1] = TD_WONT;
            rpy[2] = c;
            *rpy_len = 3;
        }
        return;
    case TDS_WILL:
        s->state = TDS_DATA;
        rpy[0] = TD_IAC;                    /* refuse client options: DONT */
        rpy[1] = TD_DONT;
        rpy[2] = c;
        *rpy_len = 3;
        return;
    case TDS_WONT:
    case TDS_DONT:
        s->state = TDS_DATA;
        return;                             /* never answer (loop guard) */
    case TDS_SB:
        if (c == TD_IAC)
            s->state = TDS_SB_IAC;
        return;                             /* subnegotiation payload skipped */
    case TDS_SB_IAC:
        s->state = (c == TD_SE) ? TDS_DATA : TDS_SB;
        return;
    }
}

/* Outbound escaping. telnet_mode: '\n' -> CRLF and 0xFF -> IAC IAC; otherwise
 * byte-transparent (raw non-telnet TCP services). Returns 1 or 2 bytes. */
static inline unsigned td_escape(unsigned char c, unsigned char *out, int telnet_mode)
{
    if (!telnet_mode) {
        out[0] = c;
        return 1;
    }
    if (c == TD_IAC) {
        out[0] = TD_IAC;
        out[1] = TD_IAC;
        return 2;
    }
    if (c == '\n') {
        out[0] = '\r';
        out[1] = '\n';
        return 2;
    }
    out[0] = c;
    return 1;
}

/* Initial server negotiation: IAC WILL SGA, IAC WILL ECHO (6 bytes). */
static unsigned td_initial(unsigned char *out)
{
    out[0] = TD_IAC;
    out[1] = TD_WILL;
    out[2] = TD_OPT_SGA;
    out[3] = TD_IAC;
    out[4] = TD_WILL;
    out[5] = TD_OPT_ECHO;
    return 6;
}

#endif /* MAUX_TELNETD_IAC_H */

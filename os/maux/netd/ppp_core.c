/* ppp_core.c -- RFC 1661/1662/1332 PPP core (A2-677). See ppp_core.h. */
#include "ppp_core.h"

/* ---- small helpers (no <string.h>: the core stays freestanding) ---- */

static void ppp_zero(void *p, int n)
{
    unsigned char *b = (unsigned char *)p;

    while (n-- > 0)
        *b++ = 0;
}

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ---- FCS-16 ---- */

#ifndef A2_CHECKSUM_ASM
uint16_t ppp_fcs16(uint16_t fcs, const unsigned char *p, int len)
{
    int i;

    while (len-- > 0) {
        fcs ^= *p++;
        for (i = 0; i < 8; i++)
            fcs = (uint16_t)((fcs & 1u) ? ((fcs >> 1) ^ 0x8408u) : (fcs >> 1));
    }
    return fcs;
}
#endif


int ppp_fcs_good(const unsigned char *body, int len)
{
    if (len < 3)
        return 0;
    return ppp_fcs16(PPP_INIT_FCS, body, len) == PPP_GOOD_FCS;
}

/* ---- framing ---- */

static int put_escaped(unsigned char *out, int n, int cap, unsigned char b)
{
    if (b == PPP_FLAG || b == PPP_ESC) {
        if (n + 2 > cap)
            return -1;
        out[n++] = PPP_ESC;
        out[n++] = (unsigned char)(b ^ PPP_ESC_XOR);
    } else {
        if (n + 1 > cap)
            return -1;
        out[n++] = b;
    }
    return n;
}

int ppp_frame_encode(unsigned proto, const unsigned char *info, int len,
                     unsigned char *out, int cap)
{
    uint16_t fcs = PPP_INIT_FCS;
    unsigned char hdr[4];
    int i, n = 0;

    if (cap < 8 || len < 0)
        return -1;
    hdr[0] = PPP_ADDR;
    hdr[1] = PPP_CTRL;
    hdr[2] = (unsigned char)(proto >> 8);
    hdr[3] = (unsigned char)proto;

    out[n++] = PPP_FLAG;
    for (i = 0; i < 4; i++) {
        fcs = ppp_fcs16(fcs, &hdr[i], 1);
        n = put_escaped(out, n, cap, hdr[i]);
        if (n < 0)
            return -1;
    }
    for (i = 0; i < len; i++) {
        fcs = ppp_fcs16(fcs, &info[i], 1);
        n = put_escaped(out, n, cap, info[i]);
        if (n < 0)
            return -1;
    }
    fcs ^= 0xFFFFu;
    n = put_escaped(out, n, cap, (unsigned char)(fcs & 0xFF));
    if (n < 0)
        return -1;
    n = put_escaped(out, n, cap, (unsigned char)(fcs >> 8));
    if (n < 0)
        return -1;
    if (n + 1 > cap)
        return -1;
    out[n++] = PPP_FLAG;
    return n;
}

int ppp_frame_decode(const unsigned char *body, int len,
                     unsigned *proto, const unsigned char **info, int *infolen)
{
    int off = 0;

    if (len < 3 || !ppp_fcs_good(body, len))
        return -1;
    len -= PPP_FCS_LEN;                       /* drop the FCS */
    if (len >= PPP_AC_LEN && body[0] == PPP_ADDR && body[1] == PPP_CTRL)
        off = PPP_AC_LEN;
    if (off >= len)
        return -1;
    if (body[off] & 0x01u) {                  /* one-byte protocol (PFC) */
        *proto = body[off];
        off += 1;
    } else {
        if (off + 2 > len)
            return -1;
        *proto = ((unsigned)body[off] << 8) | body[off + 1];
        off += 2;
    }
    *info = body + off;
    *infolen = len - off;
    return 0;
}

/* ---- streaming receiver ---- */

void ppp_rx_init(ppp_rx *rx)
{
    ppp_zero(rx, (int)sizeof *rx);
}

int ppp_rx_byte(ppp_rx *rx, unsigned char b)
{
    if (b == PPP_FLAG) {
        int rc = 0;

        if (rx->overflow) {
            rx->oversize++;
            rx->resyncs++;
            rc = -1;
        } else if (rx->len > 0) {
            const unsigned char *info;
            int ilen;

            if (ppp_frame_decode(rx->buf, rx->len, &rx->proto, &info, &ilen) == 0) {
                rx->frames++;
                rx->info_off = (int)(info - rx->buf);
                rx->plen = ilen;
                rc = 1;
            } else {
                rx->crc_errors++;
                rc = -1;
            }
        }
        rx->len = 0;
        rx->esc = 0;
        rx->overflow = 0;
        return rc;
    }
    if (b == PPP_ESC) {
        rx->esc = 1;
        return 0;
    }
    if (rx->esc) {
        b = (unsigned char)(b ^ PPP_ESC_XOR);
        rx->esc = 0;
        rx->escapes++;
    }
    if (rx->len >= PPP_MAX_FRAME) {
        rx->overflow = 1;
        return 0;
    }
    rx->buf[rx->len++] = b;
    return 0;
}

/* ---- option builders ---- */

static int put_opt_mru(unsigned char *d, int n, uint16_t mru)
{
    d[n] = PPP_OPT_MRU;
    d[n + 1] = 4;
    d[n + 2] = (unsigned char)(mru >> 8);
    d[n + 3] = (unsigned char)mru;
    return n + 4;
}

#ifndef PPP_SLIM
static int put_opt_accm(unsigned char *d, int n, uint32_t a)
{
    d[n] = PPP_OPT_ACCM;
    d[n + 1] = 6;
    d[n + 2] = (unsigned char)(a >> 24);
    d[n + 3] = (unsigned char)(a >> 16);
    d[n + 4] = (unsigned char)(a >> 8);
    d[n + 5] = (unsigned char)a;
    return n + 6;
}
#endif

static int put_opt_ip(unsigned char *d, int n, unsigned char type, uint32_t v)
{
    d[n] = type;
    d[n + 1] = 6;
    d[n + 2] = (unsigned char)(v >> 24);
    d[n + 3] = (unsigned char)(v >> 16);
    d[n + 4] = (unsigned char)(v >> 8);
    d[n + 5] = (unsigned char)v;
    return n + 6;
}

#ifndef PPP_SLIM
static int put_opt_vjhc(unsigned char *d, int n)
{
    d[n] = PPP_IPCP_COMP;
    d[n + 1] = 6;
    d[n + 2] = 0x00;
    d[n + 3] = 0x2D;
    d[n + 4] = 0x0F;    /* max-slot-id 15 (16 slots, as vjhc.h uses) */
    d[n + 5] = 0x01;    /* comp-slot-id 1 */
    return n + 6;
}
#endif

static int copy_opt(unsigned char *d, int n, const unsigned char *o, int olen)
{
    int k;

    for (k = 0; k < olen; k++)
        d[n + k] = o[k];
    return n + olen;
}

/* ---- LCP ---- */

static int lcp_build_confreq(ppp_ctx *c, unsigned char *info, int cap)
{
    int n = 4;

    /* A2-709: worst case is header + MRU (4) + ACCM (6) = 14 bytes. */
    if (cap < 14)
        return -1;
    info[0] = PPP_CONFREQ;
    info[1] = c->lcp.id++;
    if (!c->lcp.omit_mru)
        n = put_opt_mru(info, n, c->cfg.want_mru);
#ifndef PPP_SLIM
    if (!c->lcp.omit_accm)
        n = put_opt_accm(info, n, c->cfg.want_accm);
#endif
    info[2] = (unsigned char)(n >> 8);
    info[3] = (unsigned char)n;
    c->lcp.last_req = info[1];
    return n;
}

/* Answer the peer's Configure-Request: Ack the options we accept, Reject the
 * ones we do not. Returns the response packet length (code,id,len,options). */
static int lcp_eval_confreq(ppp_ctx *c, unsigned char id,
                            const unsigned char *opts, int optlen,
                            unsigned char *resp, int cap)
{
    unsigned char ack[PPP_MAX_OPTS + 8];
    int i = 0, an = 4, rn = 4, reject = 0, malformed = 0;

    resp[1] = id;
    while (i + 2 <= optlen) {
        unsigned char type = opts[i];
        int olen = opts[i + 1];

        if (olen < 2 || i + olen > optlen) {
            malformed = 1;                    /* a bad option stream: drop */
            break;
        }
        /* A2-698: an option that fits the frame can still overflow a
         * response buffer -- copy_opt() does no bounds check and the old
         * guard ran after the copy (A2-681's ASan proof). Check both
         * destinations before copying anything. */
        if (an + olen > (int)sizeof ack || rn + olen > cap) {
            malformed = 1;
            break;
        }
        if (type == PPP_OPT_MRU && olen == 4) {
            c->lcp.peer_mru = rd16(opts + i + 2);
            an = copy_opt(ack, an, opts + i, olen);
#ifndef PPP_SLIM
        } else if (type == PPP_OPT_ACCM && olen == 6) {
            c->lcp.peer_accm = rd32(opts + i + 2);
            an = copy_opt(ack, an, opts + i, olen);
#endif
        } else {
            reject = 1;
            rn = copy_opt(resp, rn, opts + i, olen);
        }
        i += olen;
        if (an + 2 > cap || rn + 2 > cap)
            break;
    }
    if (malformed)
        return 0;
    if (reject) {                             /* only the rejected options */
        resp[0] = PPP_CONFREJ;
        resp[2] = (unsigned char)(rn >> 8);
        resp[3] = (unsigned char)rn;
        return rn;
    }
    resp[0] = PPP_CONFACK;                    /* only the accepted options */
    resp[2] = (unsigned char)(an >> 8);
    resp[3] = (unsigned char)an;
    for (i = 4; i < an; i++)
        resp[i] = ack[i];
    c->lcp.peer_acked = 1;
    return an;
}

static void lcp_state_update(ppp_ctx *c)
{
    if (c->lcp.state == PPP_ST_STOPPED)
        return;
    if (c->lcp.local_acked && c->lcp.peer_acked) {
        c->lcp.state = PPP_ST_OPENED;
        c->lcp_open = 1;
        c->mtu = c->lcp.peer_mru ? c->lcp.peer_mru : c->cfg.want_mru;
    } else if (c->lcp.peer_acked) {
        c->lcp.state = PPP_ST_ACKSENT;
    } else if (c->lcp.local_acked) {
        c->lcp.state = PPP_ST_ACKRCVD;
    } else {
        c->lcp.state = PPP_ST_REQSENT;
    }
}

static int lcp_handle(ppp_ctx *c, const unsigned char *d, int len,
                      unsigned char *out, int cap)
{
    unsigned char resp[PPP_MAX_OPTS + 8];
    unsigned char code, id;
    int plen, n;

    if (len < 4) {
        c->bad_packets++;
        return 0;
    }
    code = d[0];
    id = d[1];
    plen = (int)rd16(d + 2);
    if (plen < 4 || plen > len) {
        c->bad_packets++;
        return 0;
    }

    switch (code) {
    case PPP_CONFREQ:
        c->lcp.confreq++;
        n = lcp_eval_confreq(c, id, d + 4, plen - 4, resp, (int)sizeof resp);
        if (n <= 0) {
            c->bad_packets++;
            return 0;
        }
        lcp_state_update(c);
        return ppp_frame_encode(PPP_PROTO_LCP, resp, n, out, cap);

    case PPP_CONFACK:
        c->lcp.confack++;
        if (id == c->lcp.last_req) {
            c->lcp.local_acked = 1;
            lcp_state_update(c);
        }
        return 0;

    case PPP_CONFNAK:
    case PPP_CONFREJ: {
        int i = 4;

        if (code == PPP_CONFNAK)
            c->lcp.confnak++;
        else
            c->lcp.confrej++;
        if (id != c->lcp.last_req)
            return 0;
        while (i + 2 <= plen) {
            unsigned char type = d[i];
            int olen = d[i + 1];

            if (olen < 2 || i + olen > plen)
                break;
            if (type == PPP_OPT_MRU && olen == 4) {
                if (code == PPP_CONFNAK) {
                    c->cfg.want_mru = rd16(d + i + 2);
                    c->lcp.omit_mru = 0;
                } else {
                    c->lcp.omit_mru = 1;
                }
            } else if (type == PPP_OPT_ACCM && olen == 6) {
                if (code == PPP_CONFNAK) {
                    c->cfg.want_accm = rd32(d + i + 2);
                    c->lcp.omit_accm = 0;
                } else {
                    c->lcp.omit_accm = 1;
                }
            }
            i += olen;
        }
        n = lcp_build_confreq(c, resp, (int)sizeof resp);
        if (n <= 0)
            return 0;
        c->lcp.state = PPP_ST_REQSENT;
        return ppp_frame_encode(PPP_PROTO_LCP, resp, n, out, cap);
    }

    case PPP_ECHOREQ:
        c->lcp.echoreq++;
#ifdef PPP_SLIM
        return 0; /* slim daemon: never answers LCP echo (see pppnetd) */
#else
        if (plen > (int)sizeof resp)
            plen = (int)sizeof resp;
        resp[0] = PPP_ECHOREP;
        resp[1] = id;
        resp[2] = (unsigned char)(plen >> 8);
        resp[3] = (unsigned char)plen;
        for (n = 4; n < plen; n++)
            resp[n] = d[n];
        return ppp_frame_encode(PPP_PROTO_LCP, resp, plen, out, cap);
#endif

    case PPP_ECHOREP:
        c->lcp.echorep++;
        return 0;

    case PPP_TERMREQ:
        c->lcp.termreq++;
#ifdef PPP_SLIM
        return 0; /* slim daemon: ignores TermReq (peer is gone anyway) */
#else
        resp[0] = PPP_TERMACK;
        resp[1] = id;
        resp[2] = 0;
        resp[3] = 4;
        c->lcp.state = PPP_ST_STOPPED;
        c->lcp_open = 0;
        c->up = 0;
        return ppp_frame_encode(PPP_PROTO_LCP, resp, 4, out, cap);
#endif

    case PPP_TERMACK:
        c->lcp.termack++;
        c->lcp.state = PPP_ST_STOPPED;
        c->lcp_open = 0;
        c->up = 0;
        return 0;

    default:
        c->bad_packets++;
        return 0;
    }
}

/* ---- IPCP ---- */

static int ipcp_build_confreq(ppp_ctx *c, unsigned char *info, int cap)
{
    int n = 4;

    /* A2-709: worst case is header + ADDR (6) + DNS1 (6) + VJHC (6) = 22. */
    if (cap < 22)
        return -1;
    info[0] = PPP_CONFREQ;
    info[1] = c->ipcp.id++;
    n = put_opt_ip(info, n, PPP_IPCP_ADDR, c->cfg.want_ip);
#ifndef PPP_SLIM
    n = put_opt_ip(info, n, PPP_IPCP_DNS1, c->cfg.want_dns);
#endif
#ifndef PPP_SLIM
    if (c->cfg.want_vjhc && !c->ipcp.omit_vjhc)
        n = put_opt_vjhc(info, n);
#endif
    info[2] = (unsigned char)(n >> 8);
    info[3] = (unsigned char)n;
    c->ipcp.last_req = info[1];
    return n;
}

static int ipcp_eval_confreq(ppp_ctx *c, unsigned char id,
                             const unsigned char *opts, int optlen,
                             unsigned char *resp, int cap)
{
    unsigned char ack[PPP_MAX_OPTS + 8];
    int i = 0, an = 4, rn = 4, nak = 0, reject = 0, malformed = 0;

    resp[1] = id;
    while (i + 2 <= optlen) {
        unsigned char type = opts[i];
        int olen = opts[i + 1];

        if (olen < 2 || i + olen > optlen) {
            malformed = 1;
            break;
        }
        /* A2-698: same destination check as the LCP twin -- the frame bound
         * is not the buffer bound (A2-681's IPCP ASan proof). */
        if (an + olen > (int)sizeof ack || rn + olen > cap) {
            malformed = 1;
            break;
        }
        if (type == PPP_IPCP_ADDR && olen == 6) {
            uint32_t ip = rd32(opts + i + 2);

            c->ipcp.peer_req_ip = ip;
            if (ip == 0 && c->cfg.is_server && c->cfg.assign_ip) {
                nak = 1;
                rn = put_opt_ip(resp, rn, PPP_IPCP_ADDR, c->cfg.assign_ip);
            } else {
                an = copy_opt(ack, an, opts + i, olen);
            }
#ifndef PPP_SLIM
        } else if (type == PPP_IPCP_DNS1 && olen == 6) {
            uint32_t dns = rd32(opts + i + 2);

            c->ipcp.peer_req_dns = dns;
            if (dns == 0 && c->cfg.is_server && c->cfg.assign_dns) {
                nak = 1;
                rn = put_opt_ip(resp, rn, PPP_IPCP_DNS1, c->cfg.assign_dns);
            } else {
                an = copy_opt(ack, an, opts + i, olen);
            }
#endif
#ifndef PPP_SLIM
        } else if (type == PPP_IPCP_COMP && olen >= 6) {
            unsigned val = ((unsigned)opts[i + 2] << 8) | opts[i + 3];

            if (val == PPP_VJHC_VALUE && c->cfg.assign_vjhc) {
                an = copy_opt(ack, an, opts + i, olen);
                c->ipcp.vjhc_peer = 1;
            } else {
                reject = 1;
                rn = copy_opt(resp, rn, opts + i, olen);
            }
#endif
        } else {
            reject = 1;
            rn = copy_opt(resp, rn, opts + i, olen);
        }
        i += olen;
        if (an + 2 > cap || rn + 2 > cap)
            break;
    }
    if (malformed)
        return 0;
    if (reject) {                             /* only the rejected options */
        resp[0] = PPP_CONFREJ;
        resp[2] = (unsigned char)(rn >> 8);
        resp[3] = (unsigned char)rn;
        return rn;
    }
    if (nak) {                                /* only the options to change */
        resp[0] = PPP_CONFNAK;
        resp[2] = (unsigned char)(rn >> 8);
        resp[3] = (unsigned char)rn;
        return rn;
    }
    resp[0] = PPP_CONFACK;                    /* only the accepted options */
    resp[2] = (unsigned char)(an >> 8);
    resp[3] = (unsigned char)an;
    for (i = 4; i < an; i++)
        resp[i] = ack[i];
    c->ipcp.peer_acked = 1;
    return an;
}

static void ipcp_state_update(ppp_ctx *c)
{
    if (c->ipcp.state == PPP_ST_STOPPED)
        return;
    if (c->ipcp.local_acked && c->ipcp.peer_acked) {
        c->ipcp.state = PPP_ST_OPENED;
        c->ipcp_open = 1;
        c->local_ip = c->cfg.want_ip;
        c->local_dns = c->cfg.want_dns;
        c->peer_ip = c->ipcp.peer_req_ip;
        c->peer_dns = c->ipcp.peer_req_dns;
        c->vjhc_on = c->ipcp.vjhc_local && c->ipcp.vjhc_peer;
        c->up = c->lcp_open && c->ipcp_open;
    } else if (c->ipcp.peer_acked) {
        c->ipcp.state = PPP_ST_ACKSENT;
    } else if (c->ipcp.local_acked) {
        c->ipcp.state = PPP_ST_ACKRCVD;
    } else {
        c->ipcp.state = PPP_ST_REQSENT;
    }
}

static int ipcp_handle(ppp_ctx *c, const unsigned char *d, int len,
                       unsigned char *out, int cap)
{
    unsigned char resp[PPP_MAX_OPTS + 8];
    unsigned char code, id;
    int plen, n;

    if (len < 4) {
        c->bad_packets++;
        return 0;
    }
    code = d[0];
    id = d[1];
    plen = (int)rd16(d + 2);
    if (plen < 4 || plen > len) {
        c->bad_packets++;
        return 0;
    }

    switch (code) {
    case PPP_CONFREQ:
        c->ipcp.confreq++;
        n = ipcp_eval_confreq(c, id, d + 4, plen - 4, resp, (int)sizeof resp);
        if (n <= 0) {
            c->bad_packets++;
            return 0;
        }
        ipcp_state_update(c);
        return ppp_frame_encode(PPP_PROTO_IPCP, resp, n, out, cap);

    case PPP_CONFACK:
        c->ipcp.confack++;
        if (id == c->ipcp.last_req) {
            c->ipcp.local_acked = 1;
            c->ipcp.vjhc_local = (c->cfg.want_vjhc && !c->ipcp.omit_vjhc) ? 1 : 0;
            ipcp_state_update(c);
        }
        return 0;

    case PPP_CONFNAK:
    case PPP_CONFREJ: {
        int i = 4;

        if (code == PPP_CONFNAK)
            c->ipcp.confnak++;
        else
            c->ipcp.confrej++;
        if (id != c->ipcp.last_req)
            return 0;
        while (i + 2 <= plen) {
            unsigned char type = d[i];
            int olen = d[i + 1];

            if (olen < 2 || i + olen > plen)
                break;
            if (type == PPP_IPCP_ADDR && olen == 6) {
                c->cfg.want_ip = rd32(d + i + 2);
#ifndef PPP_SLIM
            } else if (type == PPP_IPCP_DNS1 && olen == 6) {
                c->cfg.want_dns = rd32(d + i + 2);
            } else if (type == PPP_IPCP_COMP) {
                c->ipcp.omit_vjhc = 1;
#endif
            }
            i += olen;
        }
        n = ipcp_build_confreq(c, resp, (int)sizeof resp);
        if (n <= 0)
            return 0;
        c->ipcp.state = PPP_ST_REQSENT;
        return ppp_frame_encode(PPP_PROTO_IPCP, resp, n, out, cap);
    }

    case PPP_TERMREQ:
#ifdef PPP_SLIM
        return 0; /* slim daemon: ignores TermReq */
#else
        resp[0] = PPP_TERMACK;
        resp[1] = id;
        resp[2] = 0;
        resp[3] = 4;
        c->ipcp.state = PPP_ST_STOPPED;
        c->ipcp_open = 0;
        c->up = 0;
        return ppp_frame_encode(PPP_PROTO_IPCP, resp, 4, out, cap);
#endif

    case PPP_TERMACK:
        c->ipcp.state = PPP_ST_STOPPED;
        c->ipcp_open = 0;
        c->up = 0;
        return 0;

    default:
        c->bad_packets++;
        return 0;
    }
}

/* ---- public entry points ---- */

void ppp_init(ppp_ctx *c, const ppp_cfg *cfg)
{
    ppp_zero(c, (int)sizeof *c);
    c->cfg = *cfg;
    if (c->cfg.want_mru == 0)
        c->cfg.want_mru = PPP_DEFAULT_MRU;
}

int ppp_lcp_open(ppp_ctx *c, unsigned char *out, int cap)
{
    unsigned char info[PPP_MAX_OPTS];
    int n = lcp_build_confreq(c, info, (int)sizeof info);

    if (n <= 0)
        return -1;
    c->lcp.state = PPP_ST_REQSENT;
    return ppp_frame_encode(PPP_PROTO_LCP, info, n, out, cap);
}

int ppp_ipcp_open(ppp_ctx *c, unsigned char *out, int cap)
{
    unsigned char info[PPP_MAX_OPTS];
    int n = ipcp_build_confreq(c, info, (int)sizeof info);

    if (n <= 0)
        return -1;
    c->ipcp.state = PPP_ST_REQSENT;
    return ppp_frame_encode(PPP_PROTO_IPCP, info, n, out, cap);
}

int ppp_input(ppp_ctx *c, unsigned proto, const unsigned char *info, int len,
              unsigned char *out, int cap)
{
    if (len < 0) {
        c->bad_packets++;
        return 0;
    }
    c->rx_frames++;
    switch (proto) {
    case PPP_PROTO_LCP:
        return lcp_handle(c, info, len, out, cap);
    case PPP_PROTO_IPCP:
        return ipcp_handle(c, info, len, out, cap);
    case PPP_PROTO_IP:
        c->ip_rx++;
        return 0;
    case PPP_PROTO_VJHC_TCP:
    case PPP_PROTO_VJHC_UNC:
        c->vjhc_rx++;
        return 0;
    default:
        c->bad_packets++;
        return 0;
    }
}

int ppp_lcp_echo(ppp_ctx *c, const unsigned char *data, int len,
                 unsigned char *out, int cap)
{
    unsigned char info[PPP_MAX_OPTS];
    int n = 8;

    if (len < 0)
        len = 0;
    if (len > (int)sizeof info - 8)
        len = (int)sizeof info - 8;
    info[0] = PPP_ECHOREQ;
    info[1] = c->lcp.id++;
    info[2] = (unsigned char)((8 + len) >> 8);
    info[3] = (unsigned char)(8 + len);
    info[4] = (unsigned char)(c->cfg.magic >> 24);
    info[5] = (unsigned char)(c->cfg.magic >> 16);
    info[6] = (unsigned char)(c->cfg.magic >> 8);
    info[7] = (unsigned char)c->cfg.magic;
    for (n = 0; n < len; n++)
        info[8 + n] = data[n];
    n = 8 + len;
    c->lcp.echo_sent++;
    return ppp_frame_encode(PPP_PROTO_LCP, info, n, out, cap);
}

int ppp_lcp_terminate(ppp_ctx *c, unsigned char *out, int cap)
{
    unsigned char info[8];

    info[0] = PPP_TERMREQ;
    info[1] = c->lcp.id++;
    info[2] = 0;
    info[3] = 8;
    info[4] = (unsigned char)(c->cfg.magic >> 24);
    info[5] = (unsigned char)(c->cfg.magic >> 16);
    info[6] = (unsigned char)(c->cfg.magic >> 8);
    info[7] = (unsigned char)c->cfg.magic;
    return ppp_frame_encode(PPP_PROTO_LCP, info, 8, out, cap);
}

int ppp_send(ppp_ctx *c, unsigned proto, const unsigned char *data, int len,
             unsigned char *out, int cap)
{
    int n = ppp_frame_encode(proto, data, len, out, cap);

    if (n > 0) {
        c->tx_frames++;
        if (proto == PPP_PROTO_IP)
            c->ip_tx++;
        else if (proto == PPP_PROTO_VJHC_TCP || proto == PPP_PROTO_VJHC_UNC)
            c->vjhc_tx++;
    }
    return n;
}

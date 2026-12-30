/* ppp_core.h -- RFC 1661/1662/1332 PPP core for the maux serial link (A2-677).
 *
 * Freestanding (<stdint.h> only), allocation-free and 65C02-clean: the same
 * file is host-tested with gcc and cross-compiled with llvm-mos -Oz. It is the
 * link layer a real pppd speaks, next to the SLIP/CRC path (slip_crc.h) that
 * the Apple IIe gateway already uses:
 *
 *   RFC 1662  HDLC-like framing: FLAG $7E, ESC $7D, escape b^$20, Address $FF,
 *             Control $03, a 16-bit protocol id, and FCS-16 (the ones-complement
 *             of CRC-16/CCITT, verified by the $F0B8 good residual).
 *   RFC 1661  a minimal LCP: Configure-Request/Ack/Nak/Reject, Echo and
 *             Terminate, with the MRU ($0128 = 296) and ACCM (0) options.
 *   RFC 1332  a minimal IPCP: local/peer IPv4 (a 0.0.0.0 request is answered
 *             with the peer-assigned address in a Configure-Nak), primary DNS
 *             (option 129) and the RFC 1144 VJHC option ($002D).
 *
 * Two ppp_ctx can be driven against each other byte-for-byte -- the host test's
 * client <-> mock-pppd loopback -- and one ppp_ctx can be wired to the 6551.
 * All state lives in the caller's structs: 0 B of .bss here.
 */
#ifndef MAUX_NETD_PPP_CORE_H
#define MAUX_NETD_PPP_CORE_H

#include <stdint.h>

/* ---- RFC 1662 HDLC-like framing ---- */
#define PPP_FLAG      0x7E
#define PPP_ESC       0x7D
#define PPP_ESC_XOR   0x20
#define PPP_ADDR      0xFF
#define PPP_CTRL      0x03
#define PPP_INIT_FCS  0xFFFFu
#define PPP_GOOD_FCS  0xF0B8u
#define PPP_MAX_FRAME 576   /* the doc's workspace cap, as slip_crc.h uses */
#define PPP_FCS_LEN   2
#define PPP_AC_LEN    2

/* ---- protocol ids (RFC 1661) ---- */
#define PPP_PROTO_IP       0x0021
#define PPP_PROTO_VJHC_TCP 0x002D
#define PPP_PROTO_VJHC_UNC 0x002F
#define PPP_PROTO_IPCP     0x8021
#define PPP_PROTO_LCP      0xC021

/* ---- LCP/IPCP codes (RFC 1661) ---- */
#define PPP_CONFREQ 1
#define PPP_CONFACK 2
#define PPP_CONFNAK 3
#define PPP_CONFREJ 4
#define PPP_TERMREQ 5
#define PPP_TERMACK 6
#define PPP_CODEREJ 7
#define PPP_ECHOREQ 9
#define PPP_ECHOREP 10

/* ---- option types ---- */
#define PPP_OPT_MRU    1
#define PPP_OPT_ACCM   2
#define PPP_OPT_MAGIC  5
#define PPP_IPCP_COMP  2      /* RFC 1332 IP-Compression-Protocol */
#define PPP_IPCP_ADDR  3
#define PPP_IPCP_DNS1  129
#define PPP_IPCP_DNS2  131
#define PPP_VJHC_VALUE 0x002D

#define PPP_DEFAULT_MRU 296
#define PPP_MAX_OPTS    64    /* our LCP/IPCP packets are tiny and fixed */

/* ---- link states (RFC 1661 is 10 states; this is the minimal subset) ---- */
#define PPP_ST_INITIAL 0
#define PPP_ST_REQSENT 1
#define PPP_ST_ACKRCVD 2
#define PPP_ST_ACKSENT 3
#define PPP_ST_OPENED  4
#define PPP_ST_STOPPED 5

/* FCS-16: the ones-complement of CRC-16/CCITT (reflected poly $8408, init
 * $FFFF). ppp_fcs16 is incremental: start from PPP_INIT_FCS. */
uint16_t ppp_fcs16(uint16_t fcs, const unsigned char *p, int len);

/* True when an unescaped frame body (addr..info..fcs) carries a good FCS. */
int ppp_fcs_good(const unsigned char *body, int len);

/* Encode one frame: FLAG, escaped(addr,ctrl,proto,info,fcs), FLAG. Returns the
 * framed length, or -1 when it cannot fit cap. */
int ppp_frame_encode(unsigned proto, const unsigned char *info, int len,
                     unsigned char *out, int cap);

/* Decode one unescaped frame body (addr..info..fcs). Returns 0 and fills the
 * proto, info and infolen out-params, or -1 on a short/corrupt frame. Accepts
 * optional address/control and a 1- or 2-byte protocol id (tolerant receive). */
int ppp_frame_decode(const unsigned char *body, int len,
                     unsigned *proto, const unsigned char **info, int *infolen);

/* Streaming receiver. Feed bytes in arrival order; on a completed good frame
 * ppp_rx_byte returns 1 and proto/info_off/plen describe it. */
typedef struct {
    unsigned char buf[PPP_MAX_FRAME];   /* unescaped addr..info..fcs */
    int len, esc, overflow;
    unsigned proto;
    int info_off, plen;
    unsigned long frames, crc_errors, oversize, resyncs, escapes;
} ppp_rx;

void ppp_rx_init(ppp_rx *rx);
int ppp_rx_byte(ppp_rx *rx, unsigned char b);   /* 1 good, 0 need more, -1 bad */

/* Payload of the last completed frame. */
static inline const unsigned char *ppp_rx_info(const ppp_rx *rx)
{
    return rx->buf + rx->info_off;
}

/* ---- configuration ---- */
typedef struct {
    uint32_t want_ip;     /* what we ask for in our IPCP Configure-Request */
    uint32_t want_dns;    /* 0 means "assign me one" */
    uint16_t want_mru;    /* our receive MRU (0 => PPP_DEFAULT_MRU) */
    uint32_t want_accm;   /* async control character map to request */
    int want_vjhc;        /* offer the RFC 1144 VJHC compression option */
    int is_server;        /* assign the peer's address via Configure-Nak */
    uint32_t assign_ip;   /* address to hand a 0.0.0.0 request */
    uint32_t assign_dns;  /* DNS to hand a 0.0.0.0 request */
    int assign_vjhc;      /* accept the peer's VJHC option */
    uint32_t magic;       /* LCP magic number for Echo packets */
} ppp_cfg;

typedef struct {
    unsigned char state;
    unsigned char id;        /* our next identifier */
    unsigned char last_req;  /* id of our outstanding Configure-Request */
    int local_acked, peer_acked;
    int omit_mru, omit_accm; /* options the peer rejected */
    uint16_t peer_mru;       /* MRU the peer asked us to use (our send cap) */
    uint32_t peer_accm;
    unsigned long confreq, confack, confnak, confrej;
    unsigned long echoreq, echorep, echo_sent, termreq, termack, coderej;
} ppp_lcp;

typedef struct {
    unsigned char state;
    unsigned char id;
    unsigned char last_req;
    int local_acked, peer_acked;
    int omit_vjhc;              /* the peer rejected our VJHC option */
    int vjhc_local, vjhc_peer;  /* each direction's VJHC option was acked */
    uint32_t peer_req_ip, peer_req_dns;
    unsigned long confreq, confack, confnak, confrej;
} ppp_ipcp;

typedef struct {
    ppp_cfg cfg;
    ppp_lcp lcp;
    ppp_ipcp ipcp;
    /* negotiated / exposed */
    uint32_t local_ip, peer_ip, local_dns, peer_dns;
    uint16_t mtu;
    int vjhc_on;
    int lcp_open, ipcp_open, up;
    unsigned long rx_frames, tx_frames, bad_packets, dropped;
    unsigned long ip_rx, ip_tx, vjhc_rx, vjhc_tx;
} ppp_ctx;

void ppp_init(ppp_ctx *c, const ppp_cfg *cfg);

/* Send the initial Configure-Request for each layer. Framed length or -1. */
int ppp_lcp_open(ppp_ctx *c, unsigned char *out, int cap);
int ppp_ipcp_open(ppp_ctx *c, unsigned char *out, int cap);

/* Handle one received PPP packet (already frame-decoded). Writes at most one
 * framed response and returns its length, or 0 when nothing is sent back. */
int ppp_input(ppp_ctx *c, unsigned proto, const unsigned char *info, int len,
              unsigned char *out, int cap);

/* Send an LCP Echo-Request / Terminate-Request, or arbitrary data. Framed. */
int ppp_lcp_echo(ppp_ctx *c, const unsigned char *data, int len,
                 unsigned char *out, int cap);
int ppp_lcp_terminate(ppp_ctx *c, unsigned char *out, int cap);
int ppp_send(ppp_ctx *c, unsigned proto, const unsigned char *data, int len,
             unsigned char *out, int cap);

#endif /* MAUX_NETD_PPP_CORE_H */

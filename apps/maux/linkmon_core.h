/* linkmon_core.h -- live-link dashboard core for apps/maux/linkmon.c (A2-677).
 *
 * Pure C99, allocation-free and host-testable: the parsers for netd's
 * "key value" text files, the rate/ratio arithmetic (zero-division and
 * counter-wrap safe) and the 80-column renderer. linkmon.c only reads the
 * files, calls net_serial_stats() and hands the numbers here; the renderer
 * writes through tinyfmt.h, so linkmon.bin links no printf.
 *
 * The same file compiles on the host (gcc -std=c99 -Wall -Wextra -Werror -O2)
 * and for the target (llvm-mos -Oz): tinyfmt.h is the SDK's write(2)-only
 * formatter, so a host build just needs the SDK include dir on the path.
 */
#ifndef MAUX_LINKMON_CORE_H
#define MAUX_LINKMON_CORE_H

#include <stdint.h>
#include "tinyfmt.h"

#define LM_U32MAX 0xFFFFFFFFUL

/* netd.stat counters (cumulative, as netd_ipc.h writes them). */
typedef struct {
    unsigned long rx_packets, tx_packets, rx_bytes, tx_bytes;
    unsigned long crc_errors, oversize;
    unsigned long vj_compressed, vj_uncompressed;
} lm_stat;

/* netd.conf values (host-order IPv4 words). uint32_t, not unsigned: on the
 * 6502 an int is 16 bits, too small for an IPv4 address. */
typedef struct {
    uint32_t ip, mask, gw, dns;
    unsigned mtu;
} lm_conf;

/* 6551 counters from net_serial_stats(). */
typedef struct {
    unsigned long irqs, overruns, drops;
} lm_serial;

/* Computed rates for one sample interval. */
typedef struct {
    unsigned long rx_bps, tx_bps;   /* bytes per second */
    unsigned long rx_pps, tx_pps;   /* packets per second */
    unsigned long vj_ratio_pct;     /* 0..100, 0 when no TCP packets */
    int valid;                      /* 0 when dt_ms was 0 (no interval yet) */
} lm_rates;

static inline int lm_key_eq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* Parse netd.stat. Unknown keys are ignored; a malformed value leaves that
 * field alone. Returns the number of keys set. */
static inline int lm_stat_parse(const char *text, int len, lm_stat *s)
{
    int i = 0, set = 0;

    while (i < len) {
        char key[24];
        int kl = 0, eol, digits = 0;
        unsigned long v = 0;

        while (i < len && (text[i] == ' ' || text[i] == '\t' ||
                           text[i] == '\r' || text[i] == '\n'))
            i++;
        eol = i;
        while (eol < len && text[eol] != '\n')
            eol++;
        while (i < eol && text[i] != ' ' && text[i] != '\t' && kl < 23)
            key[kl++] = text[i++];
        key[kl] = '\0';
        while (i < eol && (text[i] == ' ' || text[i] == '\t'))
            i++;
        while (i < eol && text[i] >= '0' && text[i] <= '9') {
            v = v * 10UL + (unsigned long)(text[i] - '0');
            digits++;
            i++;
        }
        i = eol + 1;
        if (kl == 0 || digits == 0)
            continue;
        if (lm_key_eq(key, "rx_packets")) { s->rx_packets = v; set++; }
        else if (lm_key_eq(key, "tx_packets")) { s->tx_packets = v; set++; }
        else if (lm_key_eq(key, "rx_bytes")) { s->rx_bytes = v; set++; }
        else if (lm_key_eq(key, "tx_bytes")) { s->tx_bytes = v; set++; }
        else if (lm_key_eq(key, "crc_errors")) { s->crc_errors = v; set++; }
        else if (lm_key_eq(key, "oversize")) { s->oversize = v; set++; }
        else if (lm_key_eq(key, "vj_compressed")) { s->vj_compressed = v; set++; }
        else if (lm_key_eq(key, "vj_uncompressed")) { s->vj_uncompressed = v; set++; }
    }
    return set;
}

/* Parse a dotted-quad IPv4 literal. Returns 1 on success. */
static inline int lm_parse_dotted(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    int part = 0, val = 0, digits = 0;

    for (;; s++) {
        if (*s >= '0' && *s <= '9') {
            val = val * 10 + (*s - '0');
            if (val > 255)
                return 0;
            digits = 1;
        } else if (*s == '.' || *s == '\0') {
            if (!digits || part > 3)
                return 0;
            v = (v << 8) | (uint32_t)val;
            part++;
            val = 0;
            digits = 0;
            if (*s == '\0')
                break;
        } else {
            return 0;
        }
    }
    if (part != 4)
        return 0;
    *out = v;
    return 1;
}

/* Parse netd.conf. Returns the number of keys set. */
static inline int lm_conf_parse(const char *text, int len, lm_conf *c)
{
    int i = 0, set = 0;

    while (i < len) {
        char key[24], val[24];
        int kl = 0, vl = 0, eol;
        uint32_t a;

        while (i < len && (text[i] == ' ' || text[i] == '\t' ||
                           text[i] == '\r' || text[i] == '\n'))
            i++;
        eol = i;
        while (eol < len && text[eol] != '\n')
            eol++;
        while (i < eol && text[i] != ' ' && text[i] != '\t' && kl < 23)
            key[kl++] = text[i++];
        key[kl] = '\0';
        while (i < eol && (text[i] == ' ' || text[i] == '\t'))
            i++;
        while (i < eol && vl < 23)
            val[vl++] = text[i++];
        val[vl] = '\0';
        i = eol + 1;
        if (kl == 0)
            continue;
        if ((lm_key_eq(key, "ip") || lm_key_eq(key, "mask") ||
             lm_key_eq(key, "gw") || lm_key_eq(key, "dns")) &&
            lm_parse_dotted(val, &a)) {
            if (lm_key_eq(key, "ip")) c->ip = a;
            else if (lm_key_eq(key, "mask")) c->mask = a;
            else if (lm_key_eq(key, "gw")) c->gw = a;
            else c->dns = a;
            set++;
        } else if (lm_key_eq(key, "mtu")) {
            unsigned long v = 0;
            int ok = val[0] != '\0', j;

            for (j = 0; val[j] != '\0'; j++) {
                if (val[j] < '0' || val[j] > '9') { ok = 0; break; }
                v = v * 10UL + (unsigned long)(val[j] - '0');
            }
            if (ok && v > 0 && v <= 65535UL) {
                c->mtu = (unsigned)v;
                set++;
            }
        }
    }
    return set;
}

/* A rate over dt_ms: (now - prev) * scale / dt_ms. The modular subtraction
 * makes a 32-bit counter wrap safe; dt_ms == 0 yields 0 and a multiply that
 * would overflow saturates at LM_U32MAX rather than wrapping. */
static inline unsigned long lm_rate(unsigned long now, unsigned long prev,
                                    unsigned long dt_ms, unsigned long scale)
{
    unsigned long d;

    if (dt_ms == 0 || scale == 0)
        return 0;
    d = (now - prev) & LM_U32MAX;   /* the target's 32-bit wrap, host-stable */
    if (d > LM_U32MAX / scale)
        return LM_U32MAX;
    return (d * scale) / dt_ms;
}

/* compressed / (compressed + uncompressed) as a percentage. 0 when there is
 * no TCP traffic; 100 when everything is compressed. Never divides by zero
 * and never wraps the multiply. */
static inline unsigned long lm_vj_ratio_pct(unsigned long compressed,
                                            unsigned long uncompressed)
{
    unsigned long d;

    if (compressed > LM_U32MAX - uncompressed)
        return 0;                         /* counters wrapped: no ratio */
    d = compressed + uncompressed;
    if (d == 0)
        return 0;
    if (compressed >= d)
        return 100;
    if (d > LM_U32MAX / 100)
        return 0;                         /* cannot scale without overflow */
    return (compressed * 100UL) / d;
}

static inline void lm_rates_compute(const lm_stat *now, const lm_stat *prev,
                                    unsigned long dt_ms, lm_rates *r)
{
    r->rx_bps = lm_rate(now->rx_bytes, prev->rx_bytes, dt_ms, 1000UL);
    r->tx_bps = lm_rate(now->tx_bytes, prev->tx_bytes, dt_ms, 1000UL);
    r->rx_pps = lm_rate(now->rx_packets, prev->rx_packets, dt_ms, 1000UL);
    r->tx_pps = lm_rate(now->tx_packets, prev->tx_packets, dt_ms, 1000UL);
    r->vj_ratio_pct = lm_vj_ratio_pct(now->vj_compressed, now->vj_uncompressed);
    r->valid = dt_ms != 0;
}

/* Render the five-line 80-column dashboard through tinyfmt. 0 ok, -1 on a
 * short write. */
static inline int lm_render(int fd, const lm_conf *c, const lm_stat *s,
                            const lm_rates *r, const lm_serial *ser,
                            int link_up, unsigned long uptime_s)
{
    if (tf_puts(fd, "== Wozix link ==  ") != 0 ||
        tf_puts(fd, link_up ? "UP" : "DOWN") != 0 ||
        tf_puts(fd, "  up ") != 0 || tf_u32(fd, uptime_s) != 0 ||
        tf_puts(fd, " s") != 0 || tf_nl(fd) != 0)
        return -1;

    if (tf_puts(fd, "ip ") != 0 ||
        tf_ip4(fd, (c->ip >> 24) & 0xFF, (c->ip >> 16) & 0xFF,
               (c->ip >> 8) & 0xFF, c->ip & 0xFF) != 0 ||
        tf_puts(fd, "  mtu ") != 0 || tf_u32(fd, c->mtu) != 0 ||
        tf_puts(fd, "  gw ") != 0 ||
        tf_ip4(fd, (c->gw >> 24) & 0xFF, (c->gw >> 16) & 0xFF,
               (c->gw >> 8) & 0xFF, c->gw & 0xFF) != 0 ||
        tf_puts(fd, "  dns ") != 0 ||
        tf_ip4(fd, (c->dns >> 24) & 0xFF, (c->dns >> 16) & 0xFF,
               (c->dns >> 8) & 0xFF, c->dns & 0xFF) != 0 ||
        tf_nl(fd) != 0)
        return -1;

    if (tf_puts(fd, "rx ") != 0 || tf_u32(fd, r->rx_bps) != 0 ||
        tf_puts(fd, " B/s  ") != 0 || tf_u32(fd, r->rx_pps) != 0 ||
        tf_puts(fd, " pkt/s   tx ") != 0 || tf_u32(fd, r->tx_bps) != 0 ||
        tf_puts(fd, " B/s  ") != 0 || tf_u32(fd, r->tx_pps) != 0 ||
        tf_puts(fd, " pkt/s") != 0 || tf_nl(fd) != 0)
        return -1;

    if (tf_puts(fd, "vjhc ") != 0 || tf_u32(fd, r->vj_ratio_pct) != 0 ||
        tf_puts(fd, "% (") != 0 || tf_u32(fd, s->vj_compressed) != 0 ||
        tf_putc(fd, '/') != 0 ||
        tf_u32(fd, s->vj_compressed + s->vj_uncompressed) != 0 ||
        tf_puts(fd, ")  crc ") != 0 || tf_u32(fd, s->crc_errors) != 0 ||
        tf_puts(fd, "  oversize ") != 0 || tf_u32(fd, s->oversize) != 0 ||
        tf_nl(fd) != 0)
        return -1;

    if (tf_puts(fd, "6551 irq ") != 0 || tf_u32(fd, ser->irqs) != 0 ||
        tf_puts(fd, "  overrun ") != 0 || tf_u32(fd, ser->overruns) != 0 ||
        tf_puts(fd, "  drop ") != 0 || tf_u32(fd, ser->drops) != 0 ||
        tf_nl(fd) != 0)
        return -1;

    return 0;
}

#endif /* MAUX_LINKMON_CORE_H */

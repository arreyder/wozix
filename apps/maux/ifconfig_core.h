/* ifconfig_core.h -- pure-C validation and display for ifconfig(1) (A2-663).
 *
 * The tool is a thin wrapper: this header owns the dotted-quad/MTU validation,
 * the netd.conf edits and the exact display text (including the VJHC
 * compression ratio), so the host tests check the strings the target prints.
 */
#ifndef IFCONFIG_CORE_H
#define IFCONFIG_CORE_H

#include <stdio.h>
#include <string.h>

#include "../../os/maux/netd/netd_ipc.h"

/* Apply "ifconfig sl0 <ip> [netmask <m>] [mtu <n>]". argv[0] is the iface name
 * ("sl0"), argv[1] the address. Returns 0 applied, 1 nothing recognised (the
 * caller prints usage), 2 an invalid value (the caller prints the reason). */
static inline int ifc_apply(netd_conf *c, int argc, char **argv)
{
    int i;

    if (argc < 2)
        return 1;
    if (!ip4_parse_dotted(argv[1], &c->ip))
        return 2;
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "netmask") == 0 && i + 1 < argc) {
            if (!ip4_parse_dotted(argv[++i], &c->mask))
                return 2;
        } else if (strcmp(argv[i], "mtu") == 0 && i + 1 < argc) {
            unsigned m = 0;
            if (!netd_udec(argv[++i], &m) || m < IP4_MTU_MIN || m > IP4_MTU_MAX)
                return 2;
            c->mtu = m;
        } else {
            return 1;
        }
    }
    return 0;
}

/* VJHC efficiency: the share of link TCP packets that carried a compressed
 * header, in whole percent (0 when nothing was seen). */
static inline unsigned ifc_vjhc_pct(const netd_stat *s)
{
    unsigned long total = s->vj_compressed + s->vj_uncompressed;
    if (total == 0)
        return 0;
    return (unsigned)((s->vj_compressed * 100UL) / total);
}

/* The "ifconfig" display: sl0 plus an inet/netmask/gateway/MTU block and the
 * live counters netd publishes. Returns the length written. */
static inline int ifc_format(const netd_conf *c, const netd_stat *s,
                             const char *tap_path, int tap_enabled,
                             char *out, int cap)
{
    char ip[16], mask[16], gw[16], dns[16];
    int n;

    ip4_format_dotted(c->ip, ip, sizeof ip);
    ip4_format_dotted(c->mask, mask, sizeof mask);
    ip4_format_dotted(c->gw, gw, sizeof gw);
    ip4_format_dotted(c->dns, dns, sizeof dns);
    n = snprintf(out, (size_t)cap,
                 "sl0\n"
                 "  inet %s  netmask %s\n"
                 "  gateway %s  dns %s  mtu %u\n"
                 "  RX packets %lu  bytes %lu\n"
                 "  TX packets %lu  bytes %lu\n"
                 "  CRC errors %lu  oversize %lu\n"
                 "  VJHC compressed %lu  uncompressed %lu  (%u%%)\n"
                 "  tap %s%s\n",
                 ip, mask, gw, dns, c->mtu,
                 s->rx_packets, s->rx_bytes,
                 s->tx_packets, s->tx_bytes,
                 s->crc_errors, s->oversize,
                 s->vj_compressed, s->vj_uncompressed, ifc_vjhc_pct(s),
                 tap_enabled ? "on" : "off",
                 (tap_enabled && tap_path && *tap_path) ? tap_path : "");
    return n > 0 ? n : 0;
}

#endif /* IFCONFIG_CORE_H */

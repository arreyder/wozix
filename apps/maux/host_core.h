/* host_core.h -- the host(1) /etc/hosts surface (A2-652).
 *
 * A2-1374 moved the parser into the shared resolver core
 * (sdk/maux/include/resolve_core.h) so host(1), the resolver and every future
 * caller compile exactly one implementation. The old names remain as aliases:
 * the A2-652 host_core test still exercises this shape byte-for-byte.
 */
#ifndef HOST_CORE_H
#define HOST_CORE_H

#include <string.h>

#include "../../sdk/maux/include/resolve_core.h"

#define HC_MAX_ADDR   64    /* longest single address kept (an IPv6 literal fits) */
#define HC_MAX_ADDRS  8     /* addresses kept per lookup */
#define HC_OUT_BYTES  ((HC_MAX_ADDR + 1u) * HC_MAX_ADDRS)
#define HC_HOSTS_PATH "/etc/hosts"
#define HC_HOSTS_MAX  2048  /* /etc/hosts read cap (a BSS buffer on the target) */

/* The shared core's names, under the A2-652 app-local aliases. */
#define hc_hosts_lookup rc_hosts_lookup
#define hc_addrs_split  rc_addrs_split

#endif /* HOST_CORE_H */

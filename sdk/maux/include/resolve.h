/* resolve.h -- the shared Linux-style hostname resolver (A2-1374).
 *
 * Order: dotted-quad literal -> /etc/hosts -> /etc/resolv.conf DNS over the
 * chip's UDP:53 (ksock) -> optional CoGS RESOLVE backend -> optional
 * netd/a2netgw gateway. The first three steps are the pure core
 * <resolve_core.h>; this header is the runtime surface the tools link.
 *
 * Fail-closed: a missing chip, a missing config file or a missing gateway all
 * end in -1 with errno, never a silent empty answer. maux_resolve_chip() skips
 * the gateway so a caller that shares the SSC with a login session can use the
 * chip path without ever touching the serial line.
 */
#ifndef MAUX_RESOLVE_H
#define MAUX_RESOLVE_H

#include "resolve_core.h"

#ifndef MAUX_RESOLVE_HOSTS_PATH
#define MAUX_RESOLVE_HOSTS_PATH "/etc/hosts"
#endif
#ifndef MAUX_RESOLVE_CONF_PATH
#define MAUX_RESOLVE_CONF_PATH  "/etc/resolv.conf"
#endif

/* A backend for the CoGS RESOLVE operation (card op $0B). No userland syscall
 * exposes the CoGS driver entry today, so nothing installs one in-tree: the
 * slot stays empty and the resolver fails over cleanly. When a kernel/driver
 * backend appears, it installs here and is tried after the literal and
 * /etc/hosts steps, before the ksock UDP transport (A2-1416), so a CoGS
 * answer short-circuits UDP DNS; any failure falls through to it. Returns 0
 * and fills *out, or -1 with errno. */
typedef int (*maux_resolve_chip_fn)(const char *name, ip4_addr *out);
void maux_resolve_set_chip_backend(maux_resolve_chip_fn fn);

/* A2-1397: prove a CoGS with SYS_KSTAT op 3 (ENOSYS: the read-only presence
 * scan) and install the card's RESOLVE ($0B) as the chip backend. 0, or -1
 * with errno ENODEV when no card is proven -- the caller ignores the result
 * and the resolver's fail-closed order is unchanged. LLVM-MOS only (it
 * links the port layer); a cc65 program fails to link on this symbol. */
int maux_resolve_install_cogs(void);

/* Allow (nonzero, the default) or refuse the netd/a2netgw gateway fallback.
 * The chip path and the installed backend do not consult this switch. */
void maux_resolve_set_gateway(int enabled);

/* Resolve to the first address: 0 with *out set, or -1 with errno. */
int maux_resolve(const char *name, ip4_addr *out);

/* Every address, NUL-separated (net_resolve's shape); returns the count. */
int maux_resolve_list(const char *name, char *out, unsigned cap);

/* Chip-only order: literal -> /etc/hosts -> chip DNS -> chip backend. No
 * gateway; fails ENODEV/ENOSYS when no chip path exists. */
int maux_resolve_chip(const char *name, ip4_addr *out);

/* A2-1614: the client-side bridge for the network tools. `host` is either a
 * dotted IPv4 literal -- copied byte-for-byte with no I/O -- or a name, which
 * goes through the same chip-only order as maux_resolve_chip (/etc/hosts, the
 * W5100 DNS query, the CoGS backend). The SSC gateway is NEVER a step here:
 * a client that shares the serial line with a getty can call this without
 * ever touching it (A2-1253). Writes `out` only on success; 0, or -1 with
 * errno (fail-closed, never 0.0.0.0 or a partial address). */
#define MAUX_RESOLVE_LITERAL_MAX 16
int maux_resolve_literal(const char *host, char *out, unsigned cap);


#endif /* MAUX_RESOLVE_H */

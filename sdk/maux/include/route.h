/* route.h -- the Linux-style longest-prefix-match route table (A2-1374).
 *
 * The parser and selector are pure C (<route_core.h>); this header is the
 * runtime surface: /etc/route.conf, the driver-log interface check and the
 * built-in default table used when the file is absent.
 */
#ifndef MAUX_ROUTE_H
#define MAUX_ROUTE_H

#include "route_core.h"

#define MAUX_ROUTE_CONF_PATH "/etc/route.conf"

/* The interfaces the machine actually has: the w5100/cogs bits come from the
 * driver log at /var/log/dmesg, sl0 from a readable netd.conf (the serial
 * gateway's own state file). No probe writes anywhere. */
unsigned maux_ifaces_up(void);

/* Read /etc/route.conf (or MAUX_ROUTE_DEFAULT_TEXT when absent/empty) and
 * return the routes. Caller's table, RT_MAX entries; returns the count. */
int maux_route_table(maux_route *tab, int max);

/* Longest-prefix pick for dst against the configured table and the present
 * interfaces. Returns 0 (a table route), 1 (the single-distro fallback) or -1
 * with errno (ENOENT: nothing can carry dst, no interface present). */
int maux_route_pick(ip4_addr dst, maux_route *out);

#endif /* MAUX_ROUTE_H */

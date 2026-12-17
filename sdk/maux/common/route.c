/* route.c -- the runtime route table around the pure route_core.h parser
 * (A2-1374).
 *
 * Separate .o, like resolve.c: only a reference to maux_route_* pulls it in,
 * so non-callers pay 0 B and no kernel byte changes. The interface list is
 * observation only: the w5100/cogs bits come from the driver log
 * (/var/log/dmesg, the same tags ping.c and w5100ctl scan) and sl0 from a
 * readable netd.conf; nothing probes hardware.
 */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "../include/route.h"

#define ROUTE_DMESG_MAX  512     /* the driver log window scanned */
#define ROUTE_CONF_MAX   1024    /* /etc/route.conf read cap */

/* netd's two state directories (netd_ipc.h): /var/run when the kernel VFS can
 * write it, the Minix volume otherwise. Only a readable netd.conf counts --
 * this object deliberately does not link netd_ipc.h, whose inline codec
 * does not fit the cc65 frame budget. */
#define ROUTE_NETD_CONF_1 "/var/run/netd.conf"
#define ROUTE_NETD_CONF_2 "/mnt/MINIX/var/run/netd.conf"

static maux_route pick_tab[RT_MAX];       /* maux_route_pick's work table */

static MAUX_NOINLINE int read_file(const char *path, char *buf, unsigned cap)
{
    int fd = open(path, O_RDONLY), n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

/* The readable netd.conf path, or 0. Both opens are read-only. */
static MAUX_NOINLINE const char *netd_conf_path(void)
{
    int fd = open(ROUTE_NETD_CONF_1, O_RDONLY);

    if (fd >= 0) {
        close(fd);
        return ROUTE_NETD_CONF_1;
    }
    fd = open(ROUTE_NETD_CONF_2, O_RDONLY);
    if (fd >= 0) {
        close(fd);
        return ROUTE_NETD_CONF_2;
    }
    return 0;
}

unsigned maux_ifaces_up(void)
{
    static unsigned char log[ROUTE_DMESG_MAX];
    unsigned mask = 0;
    int n = read_file("/var/log/dmesg", (char *)log, sizeof log);

    if (n > 0)
        mask = rt_ifaces_from_dmesg(log, (unsigned)n);
    if (netd_conf_path() != 0)
        mask |= MAUX_IFACE_SL0;
    return mask;
}

MAUX_NOINLINE int maux_route_table(maux_route *tab, int max)
{
    static char text[ROUTE_CONF_MAX];
    const char *netd;
    int n = read_file(MAUX_ROUTE_CONF_PATH, text, sizeof text);
    int count = 0;

    if (n > 0)
        count = rt_parse(text, n, tab, max);
    if (count <= 0)
        count = rt_parse(MAUX_ROUTE_DEFAULT_TEXT,
                         (int)strlen(MAUX_ROUTE_DEFAULT_TEXT), tab, max);
    netd = netd_conf_path();
    if (netd != 0) {
        int sn = read_file(netd, text, sizeof text);
        if (sn > 0)
            count = rt_sl0_routes(text, sn, tab, count, max);
    }
    return count;
}

int maux_route_pick(ip4_addr dst, maux_route *out)
{
    int n = maux_route_table(pick_tab, RT_MAX);
    int r;

    if (n <= 0 || !out) {
        errno = ENOENT;
        return -1;
    }
    r = rt_lookup(pick_tab, n, maux_ifaces_up(), dst, out);
    if (r < 0) {
        errno = ENOENT;
        return -1;
    }
    return r;
}

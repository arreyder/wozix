/* route -- show or change routes (A2-663), Linux-style table (A2-1374).
 *
 *   route               numeric route table (/etc/route.conf + sl0)
 *   route -n            the same, numeric
 *   route get <dest>    selected route for a dotted-quad <dest>
 *   route show          netd's sl0 view (A2-663, unchanged)
 *   route add default gw <ip>   validate and write netd.conf (unchanged)
 *
 * The table combines /etc/route.conf (or the built-in default: w5100
 * 192.0.2.0/24, cogs 203.0.113.0/24, default via the W5100 gateway) with the
 * sl0 link routes read from netd.conf. Interfaces the machine does not have
 * are skipped. `route get` takes the longest-prefix match; like iproute2 it
 * takes an address, not a name (the shared resolver stays out of this binary).
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../../os/maux/netd/netd_ipc.h"
#include "../../sdk/maux/include/route.h"

static int read_file(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY), n;
    if (fd < 0)
        return -1;
    n = read(fd, buf, (unsigned)cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

static void write_file(const char *path, const char *buf, int len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    (void)write(fd, buf, (unsigned)len);
    close(fd);
}

/* The netd sl0 view (A2-663): `route show` and the base the table extends. */
static void show(const netd_conf *c)
{
    char net[16], mask[16], gw[16];

    ip4_format_dotted(c->ip & c->mask, net, sizeof net);
    ip4_format_dotted(c->mask, mask, sizeof mask);
    ip4_format_dotted(c->gw, gw, sizeof gw);
    printf("Kernel IP routing table (sl0)\n");
    printf("Destination     Gateway         Genmask         Iface\n");
    printf("%-15s %-15s %-15s %s\n", net, "*", mask, "sl0");
    printf("%-15s %-15s %-15s %s\n", "0.0.0.0", gw, "0.0.0.0", "sl0");
}

static int dump_table(void)
{
    static maux_route tab[RT_MAX];
    static char text[2048];
    int n = maux_route_table(tab, RT_MAX);
    int len = rt_format_table(tab, n, maux_ifaces_up(), text, sizeof text);

    if (len < 0) {
        fputs("route: table too large\n", stderr);
        return 1;
    }
    fwrite(text, 1, (unsigned)len, stdout);
    return 0;
}

static int route_get(const char *arg)
{
    ip4_addr dst;
    maux_route rt;
    char line[128];

    if (!ip4_parse_dotted(arg, &dst)) {
        fprintf(stderr, "route: %s: not a dotted-quad address\n", arg);
        return 2;
    }
    if (maux_route_pick(dst, &rt) < 0) {
        fprintf(stderr, "route: no route to %s\n", arg);
        return 1;
    }
    if (rt_format_get(dst, &rt, line, sizeof line) < 0) {
        fputs("route: cannot format the route\n", stderr);
        return 1;
    }
    fputs(line, stdout);
    return 0;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs("usage: route [-n] | route get <dest> | route show | "
          "route add default gw <ip>\n", stderr);
        return 0;
    }
    netd_conf c;
    char text[512];

    netd_conf_default(&c);
    if (read_file(NETD_CONF_PATH, text, sizeof text) > 0)
        (void)netd_conf_parse(text, (int)strlen(text), &c);

    if (argc == 1 || (argc == 2 && strcmp(argv[1], "-n") == 0))
        return dump_table();
    if (argc == 3 && strcmp(argv[1], "get") == 0)
        return route_get(argv[2]);
    if (argc == 2 && strcmp(argv[1], "show") == 0) {
        show(&c);
        return 0;
    }
    if (argc == 5 && strcmp(argv[1], "add") == 0 && strcmp(argv[2], "default") == 0 &&
        strcmp(argv[3], "gw") == 0) {
        ip4_addr gw;
        int n;
        if (!ip4_parse_dotted(argv[4], &gw)) {
            fputs("route: invalid gateway address\n", stderr);
            return 2;
        }
        c.gw = gw;
        n = netd_conf_format(&c, text, sizeof text);
        write_file(NETD_CONF_PATH, text, n);
        return 0;
    }
    fputs("usage: route [-n] | route get <dest> | route show | "
          "route add default gw <ip>\n", stderr);
    return 2;
}

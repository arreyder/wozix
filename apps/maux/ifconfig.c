/* ifconfig -- show or set netd's sl0 interface (A2-663).
 *
 *   ifconfig                                         show
 *   ifconfig sl0 <ip> [netmask <m>] [mtu <n>]        set + write netd.conf
 *
 * File-backed state only (netd_ipc.h): no new syscalls, no daemon round trip.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "ifconfig_core.h"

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

int main(int argc, char **argv)
{
    netd_conf c;
    netd_stat st;
    char text[1024];

    netd_conf_default(&c);
    if (read_file(NETD_CONF_PATH, text, sizeof text) > 0)
        (void)netd_conf_parse(text, (int)strlen(text), &c);
    netd_stat_zero(&st);
    if (read_file(NETD_STAT_PATH, text, sizeof text) > 0)
        (void)netd_stat_parse(text, (int)strlen(text), &st);

    if (argc == 1) {
        ifc_format(&c, &st, NETD_TAP_PATH, 0, text, sizeof text);
        fputs(text, stdout);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "sl0") != 0) {
        fprintf(stderr, "ifconfig: unknown interface %s\n", argv[1]);
        return 2;
    }
    switch (ifc_apply(&c, argc - 1, argv + 1)) {
    case 0:
        break;
    case 2:
        fputs("ifconfig: invalid address or MTU (IPv4 dotted quad, MTU 240..576)\n", stderr);
        return 2;
    default:
        fputs("usage: ifconfig [sl0 <ip> [netmask <mask>] [mtu <n>]]\n", stderr);
        return 2;
    }
    {
        int n = netd_conf_format(&c, text, sizeof text);
        write_file(NETD_CONF_PATH, text, n);
    }
    return 0;
}

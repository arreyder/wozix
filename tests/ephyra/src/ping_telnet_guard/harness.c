/* A2-1269 ping_telnet_guard harness (ROCK Slice 38): drives the pinned
 * A2-1249 ping_fmt.h and A2-1253 telnet_cli.h contracts over a script.
 *
 * Input, one line per case:
 *   P <flags> <backend> <held>     ping_pick_mode + ping_serial_block
 *                                  flags: 1 -I, 2 -T, 4 explicit port, 8 is_ip,
 *                                  16 netd, 32 chip, 64 -S flag; backend:
 *                                  0 unset, 1 "netd", 2 "ksock"; serial is
 *                                  requested by the flag OR backend==netd
 *                                  (ping.c serial_requested(), A2-1249)
 *   A <ping-argv-pool-idx>         ping.c main() argv scan, transcribed
 *                                  (ping.c owns no pure argv helper)
 *   T <telnet-argv-pool-idx> <b>   tel_args_parse + tel_transport_pick +
 *                                  tel_env_forces_gateway, exit per telnet.c
 *   G <host-idx> <port-idx> <tcp>  ping_host_is_ipv4 + ping_build_target +
 *                                  ping_parse_chip_target (port-idx 0 = none)
 *
 * Output per case (hex fields: "-" absent, "00" empty):
 *   X <kind>
 *   P: M mode, S serial_requested, B block reason, R refusal reason, E exit
 *   A: E exit, H host hex, F flags, C count, I interval, p port hex
 *   T: H host, P port, s serial, h help, e error, b bad, f prefer,
 *      r refuse_gateway, v env_forces, E exit (99 = proceed to net_open)
 *   G: V host-is-ipv4, B build rc, T target hex, C chip-parse rc,
 *      i ip hex, p port
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ping_fmt.h"
#include "telnet_cli.h"

#ifndef PTG_BUILD_TAG
#define PTG_BUILD_TAG "?"
#endif

static const char *const ping_argv_pool[][6] = {
    {"1.2.3.4", 0, 0, 0, 0, 0},
    {"-S", "1.2.3.4:80", 0, 0, 0, 0},
    {"-h", "1.2.3.4", 0, 0, 0, 0},
    {"--help", 0, 0, 0, 0, 0},
    {"-I", "-T", "host", 0, 0, 0},
    {"-c", "0", "host", 0, 0, 0},
    {"-c", "1001", "host", 0, 0, 0},
    {"-p", "0", "host", 0, 0, 0},
    {"-x", "host", 0, 0, 0, 0},
    {"host", "extra", 0, 0, 0},
    {0, 0, 0, 0, 0, 0},
    {"-c", 0, 0, 0, 0, 0},
    {"-", 0, 0, 0, 0, 0},
    {"-i", "601", "host", 0, 0, 0},
    {"-T", "-S", "-c", "2", "-i", "5"},
};

static const char *const telnet_argv_pool[][5] = {
    {"--help", 0, 0, 0, 0},
    {"-h", "host", "9999", 0, 0},
    {"host", 0, 0, 0, 0},
    {"-s", "host", 0, 0, 0},
    {"--serial", "host:23", 0, 0, 0},
    {"-x", "host", 0, 0, 0},
    {"host", "23", "extra", 0, 0},
    {"--", "-h", 0, 0, 0},
    {"host", "23", 0, 0, 0},
    {0, 0, 0, 0, 0},
    {"--nope", 0, 0, 0, 0},
    {"-", "23", 0, 0, 0},
    {"host", "--help", 0, 0, 0},
    {"-s", "--serial", "host", 0, 0},
    {"--", "--help", "23", 0, 0},
    {"-h", 0, 0, 0, 0},
};

static const char *const host_pool[] = {
    "1.2.3.4", "example.com", "1.2.3.4:80", "1.2.3.4:0", "1.2.3.4:65536",
    "1.2.3.4:abc", "256.1.1.1", "1.2.3", "host:", "a b", "", ":80",
    "1.2.3.4:80:90", "host-name_1",
};

static const char *const port_pool[] = {"80", "0", "65535", "65536", "abc", ""};

static void hex(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!s) {
        putchar('-');
        return;
    }
    if (!*p) {
        fputs("00", stdout);
        return;
    }
    while (*p)
        printf("%02x", *p++);
}

static const char *backend_str(int b)
{
    return b == 1 ? "netd" : b == 2 ? "ksock" : 0;
}

/* ping.c serial_requested(): -S, or MAUX_NET_BACKEND=netd (the SDK opt-in
 * means the same for ping -- the opposite of telnet's A2-1253 env rule). */
static int ping_serial_req(int flag, const char *backend)
{
    return flag || (backend && strcmp(backend, "netd") == 0);
}

static void do_ping_mode(int flags, int backend, int held)
{
    int serial = ping_serial_req(flags & 64, backend_str(backend));
    int mode = ping_pick_mode(flags & 1, flags & 2, flags & 4, flags & 8,
                              flags & 16, flags & 32, serial);
    int block = ping_serial_block(flags & 32, held, serial);
    int reason = 0, exitc = 0;
    if (mode == PING_MODE_ERR_USAGE)
        exitc = 2;
    else if (mode == PING_MODE_ERR_CHIP_ICMP) {
        reason = PING_MODE_ERR_CHIP_ICMP;
        exitc = 2;
    } else if (mode == PING_MODE_GATEWAY && block != PING_SERIAL_OK) {
        reason = block;
        exitc = 2;
    }
    printf("M %d\nS %d\nB %d\nR %d\nE %d\n", mode, serial, block, reason, exitc);
}

/* Transcription of the ping.c main() argv scan (lines pinned by source). */
static void do_ping_argv(int idx)
{
    char buf[6][32];
    char *argv[8];
    const char *host = 0, *port_opt = 0;
    long count = 4, interval = 60;
    int force_icmp = 0, force_tcp = 0, serial = 0, exitc = 0;
    int argc = 1, i;

    argv[0] = (char *)"ping";
    for (i = 0; i < 6 && ping_argv_pool[idx][i]; ++i) {
        strncpy(buf[i], ping_argv_pool[idx][i], sizeof buf[i] - 1);
        buf[i][sizeof buf[i] - 1] = 0;
        argv[argc++] = buf[i];
    }
    argv[argc] = 0;
    for (i = 1; i < argc && !exitc; ++i) {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
            count = atol(argv[++i]);
        else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port_opt = argv[++i];
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            interval = atol(argv[++i]);
        else if (strcmp(argv[i], "-I") == 0)
            force_icmp = 1;
        else if (strcmp(argv[i], "-T") == 0)
            force_tcp = 1;
        else if (strcmp(argv[i], "-S") == 0)
            serial = 1;
        else if (argv[i][0] == '-' && argv[i][1] != '\0')
            exitc = 2;
        else if (!host)
            host = argv[i];
        else
            exitc = 2;
    }
    if (!exitc && !host)
        exitc = 2;
    if (!exitc && (count < 1 || count > 1000 || interval < 0 || interval > 600))
        exitc = 2;
    fputs("E ", stdout);
    printf("%d\nH ", exitc);
    hex(host);
    printf("\nF %d\nC %ld\nI %ld\np ", force_icmp | force_tcp << 1 | serial << 2,
           count, interval);
    hex(port_opt);
    putchar('\n');
}

static void do_telnet(int idx, int backend)
{
    char buf[5][32];
    char *argv[7];
    struct tel_args a;
    struct tel_transport tx;
    const char *be = backend_str(backend);
    int envf = tel_env_forces_gateway(be);
    int argc = 1, i, exitc;

    argv[0] = (char *)"telnet";
    for (i = 0; i < 5 && telnet_argv_pool[idx][i]; ++i) {
        strncpy(buf[i], telnet_argv_pool[idx][i], sizeof buf[i] - 1);
        buf[i][sizeof buf[i] - 1] = 0;
        argv[argc++] = buf[i];
    }
    argv[argc] = 0;
    tel_args_parse(argv, argc, &a);
    tel_transport_pick(&a, &tx);
    if (a.help)
        exitc = TEL_EXIT_OK;
    else if (a.error == TEL_ERR_OPTION || a.error == TEL_ERR_EXTRA)
        exitc = TEL_EXIT_USAGE;
    else if (!a.host)
        exitc = TEL_EXIT_USAGE;
    else if (tx.refuse_gateway && envf)
        exitc = TEL_EXIT_NO_SERIAL;
    else
        exitc = 99; /* proceeds: net_prefer_ksock + net_refuse_gateway */
    fputs("H ", stdout);
    hex(a.host);
    fputs("\nP ", stdout);
    hex(a.port);
    printf("\ns %d\nh %d\ne %d\nb ", a.serial, a.help, a.error);
    hex(a.bad);
    printf("\nf %d\nr %d\nv %d\nE %d\n", tx.prefer_ksock, tx.refuse_gateway,
           envf, exitc);
}

static void do_ping_target(int hidx, int pidx, int force_tcp)
{
    const char *host = host_pool[hidx];
    const char *port_opt = pidx ? port_pool[pidx - 1] : 0;
    char target[PING_TARGET_MAX];
    unsigned char ip[4] = {0, 0, 0, 0};
    unsigned port = 0;
    int brc = ping_build_target(host, port_opt, force_tcp ? 1 : 0, target,
                                sizeof target);
    int crc = -1;
    if (brc == 0)
        crc = ping_parse_chip_target(target, ip, &port);
    printf("V %d\nB %d\nT ", ping_host_is_ipv4(host, port_opt), brc);
    hex(brc == 0 ? target : 0);
    printf("\nC %d\ni %02x%02x%02x%02x\np %u\n", crc, ip[0], ip[1], ip[2], ip[3],
           port);
}

int main(void)
{
    char line[256];

    printf("Z %s\n", PTG_BUILD_TAG);
    while (fgets(line, sizeof line, stdin)) {
        int x, y, z;
        if (line[0] == 'P' && sscanf(line + 1, "%d %d %d", &x, &y, &z) == 3) {
            puts("X 0");
            do_ping_mode(x, y, z);
        } else if (line[0] == 'A' && sscanf(line + 1, "%d", &x) == 1) {
            puts("X 1");
            do_ping_argv(x);
        } else if (line[0] == 'T' && sscanf(line + 1, "%d %d", &x, &y) == 2) {
            puts("X 2");
            do_telnet(x, y);
        } else if (line[0] == 'G' && sscanf(line + 1, "%d %d %d", &x, &y, &z) == 3) {
            puts("X 3");
            do_ping_target(x, y, z);
        } else {
            printf("E bad line %s", line);
            return 1;
        }
        fflush(stdout);
    }
    return 0;
}

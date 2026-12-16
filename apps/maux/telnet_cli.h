/* telnet_cli.h -- pure C99 CLI/transport core for the maux telnet client.
 *
 * Zero maux-only headers: compiles under host gcc -std=c99 -Wall -Wextra
 * -Werror and llvm-mos, so it is unit-tested on Linux (telnet_host_test.c)
 * and shipped unchanged on the 6502.
 *
 * The transport rule is the point. The Slot 3 Uthernet II W5100 (ksock) is
 * always preferred, and the a2netgw serial gateway on the Slot 2 SSC is
 * OPT-IN. On real silicon the SSC is the getty console, and an unguarded
 * fallback puts HDLC frames ("~1 H ... ~") over a live login session
 * (A2-1253, observed on the bench 2026-12-16: `telnet --help` was parsed as
 * a host, so the fallback ran and stamped the terminal).
 *
 * The split is deliberate: this header owns the argv scan and the transport
 * policy (both pure, both host-tested), telnet.c owns the maux calls that
 * carry it out (net_prefer_ksock / net_refuse_gateway) and the session loop.
 */
#ifndef MAUX_TELNET_CLI_H
#define MAUX_TELNET_CLI_H

#include <string.h>

/* Exit codes. 1 and 2 follow ping's A2-1249 convention (2 = usage); 3 is new
 * so a script can tell "this target needs the serial gateway" from "bad
 * arguments" and from a real network failure. */
#define TEL_EXIT_OK        0    /* clean remote EOF or ^] q */
#define TEL_EXIT_NET       1    /* connect/network/session error */
#define TEL_EXIT_USAGE     2    /* bad flag or target: nothing was opened */
#define TEL_EXIT_NO_SERIAL 3    /* target needs the SSC gateway, --serial not given */

/* tel_args.error */
#define TEL_ERR_NONE   0
#define TEL_ERR_OPTION 1            /* an unknown option, e.g. -x, --nope */
#define TEL_ERR_EXTRA  2            /* a third positional argument */

struct tel_args {
    const char *host;       /* first positional argument, or 0 */
    const char *port;       /* optional second positional argument, or 0 */
    int serial;             /* -s/--serial: the a2netgw gateway is allowed */
    int help;               /* -h/--help: stop, print usage, open nothing */
    int error;              /* TEL_ERR_*: the scan stopped on a bad argument */
    const char *bad;        /* the offending argument; 0 unless error */
};

/* What telnet.c then hands to the SDK. */
struct tel_transport {
    int prefer_ksock;       /* net_prefer_ksock(): always 1 */
    int refuse_gateway;     /* net_refuse_gateway(): 1 unless --serial */
};

/* Scan argv[1..argc-1]. Pure: no I/O, no globals, no maux calls, so the host
 * test can drive every shape of command line. "-" is a host and "--" ends the
 * options (both standard, and both reachable on a real //e keyboard). The
 * first unknown option or third positional argument stops the scan. -h/--help
 * stops it immediately: help wins over anything that follows it. */
static void tel_args_parse(char *const *argv, int argc, struct tel_args *a)
{
    int i, end = 0;

    memset(a, 0, sizeof *a);
    for (i = 1; i < argc; ++i) {
        const char *s = argv[i];

        if (!end && s[0] == '-' && s[1] != '\0') {
            if (strcmp(s, "--") == 0) {
                end = 1;
            } else if (strcmp(s, "-h") == 0 || strcmp(s, "--help") == 0) {
                a->help = 1;
                return;
            } else if (strcmp(s, "-s") == 0 || strcmp(s, "--serial") == 0) {
                a->serial = 1;
            } else {
                a->error = TEL_ERR_OPTION;
                a->bad = s;
                return;
            }
        } else if (!a->host) {
            a->host = s;
        } else if (!a->port) {
            a->port = s;
        } else {
            a->error = TEL_ERR_EXTRA;
            a->bad = s;
            return;
        }
    }
}

/* The guard, pure so the host test holds it: the chip is always preferred and
 * the serial gateway is opt-in. Deliberately not "refuse_gateway = !serial"
 * inline in main() -- this is the rule A2-1253 was filed about, and a test
 * that pins it is the only thing stopping the next edit from making the
 * fallback silent again. */
static void tel_transport_pick(const struct tel_args *a, struct tel_transport *t)
{
    t->prefer_ksock = 1;
    t->refuse_gateway = !a->serial;
}

/* A2-1253: MAUX_NET_BACKEND=netd makes net_prefer_ksock(1) a no-op inside the
 * SDK, so net_refuse_gateway -- which guards the chip path -- never runs and
 * the gateway is used whatever the app asked for. The environment must not be
 * able to put frames on the SSC behind the app's back, so an explicit netd
 * override counts as "there is no chip for this target" and --serial is still
 * required. Pure: main() passes getenv()'s value in. */
static int tel_env_forces_gateway(const char *backend)
{
    return backend != 0 && strcmp(backend, "netd") == 0;
}

#endif /* MAUX_TELNET_CLI_H */

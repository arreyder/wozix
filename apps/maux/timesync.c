/* timesync -- RFC 868 time client (and SNTP query builder) for maux.
 *
 *   timesync [-s] [-p port] <host>   RFC 868 Time Protocol over TCP (default 37);
 *                                    -s sets the system clock to it (root)
 *   timesync --sntp-query <host>     print a 48-byte SNTP client request (hex)
 *
 * RFC 868 returns 4 big-endian bytes = seconds since 1900-01-01 UTC; it works
 * today because the maux gateway (a2netgw v3 over the SSC) is TCP-only, with
 * no UDP sendto. The matching RFC 5905 SNTP 48-byte builder/parser lives in
 * lanfmt.h (lan_sntp_build/lan_sntp_parse) and is exercised by the host test,
 * ready for the future Uthernet II UDP/123 path. Printing the time is enough
 * to set the maux clock from /etc/rc; maux has no RT clock syscall to call.
 *
 * A2-1361: `--cogs [--cogs-slot N]` reads the A2CoGS card's NTP clock instead
 * (TIME $05, else LOCALTIME $0F with the PREFS $06 timezone) and needs no
 * network on the Apple II. A2-1415: every command is one owned
 * cogs_open_default() + cogs_aq_time_once() transaction -- the SYS_KSTAT
 * op-3 gate, a fresh session closed on every path, no raw FIFO access --
 * so a missing, busy or erroring card is a fast, clean no-op for the boot
 * path and never leaves the FIFO lease held.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>
#include <maux.h>
#include <offload.h>          /* A2-1768: WOZIX_NO_OFFLOAD */
#include <net.h>
#include <stdio.h>
#include <resolve.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lanfmt.h"

/* Epoch audit (A2-1426, closing the A2-1360 fixup): the RFC 868 TCP reply
 * counts seconds since 1900-01-01, so 1970-01-01 is 2208988800 later -- that
 * constant belongs ONLY to the host path below. The A2CoGS LOCALTIME reply
 * counts seconds since 1904-01-01, exactly 2082844800 before 1970
 * (COGS_EPOCH_1904 in <cogs.h>); the two differ by the four years
 * 1900..1903 (126144000 s). cogsctl's formatter (cogsctl_core.h) already
 * subtracts 2082844800UL for its 1904 input, and cogs_aq_time_once does the
 * same for LOCALTIME. Never use one constant for the other epoch. */
#define RFC868_1970_1900 2208988800UL

static void usage(void)
{
    fprintf(stderr, "usage: timesync [-s] [-p port] <host>\n"
                    "       timesync --sntp-query <host>\n"
                    "       timesync --cogs [--cogs-slot 1..7] [-s] [host]\n");
}

/* --- A2CoGS card access (A2-1415: one owned transaction per command) ---
 * The card is talked to only through the owned async service: a fresh
 * cogs_open_default() session per command (the SYS_KSTAT op-3 gate, the
 * presence scan on ENOSYS, an explicit --cogs-slot hint) and
 * cogs_aq_time_once(), which closes the session on every path -- so a
 * failure releases the FIFO lease immediately and the next command starts
 * clean. There is no raw FIFO access left in this file.
 * --------------------------------------------------------------------- */
static unsigned char cogs_slot;

static struct cogs_aq cogs_aq;
static struct cogs_port cogs_port;

/* Sleep a few 60 Hz ticks between non-blocking polls (httpget's idiom),
 * so a poll loop never starves the SSC/W5100 handlers. */
static void cogs_tick_wait(void)
{
    struct maux_tickinfo tick;

    if (maux_tick(&tick) == 0)
        (void)maux_poll(0, tick.ticks + 6);
}

/* One owned CoGS session per command (A2-1457 fold): the shared
 * opener does slot discovery (SYS_KSTAT op 3, else the presence scan
 * on ENOSYS, else the --cogs-slot hint), and cogs_aq_time_once()
 * closes the session on every path after the TIME/PREFS/LOCALTIME
 * transaction, so a failure releases the FIFO lease immediately.
 * 1 = *out set, 0 = no card / busy lease / no usable clock. */
static int cogs_get_time(unsigned long *out)
{
    if (cogs_open_default(&cogs_aq, &cogs_port, cogs_slot) != 0)
        return 0;
    if (cogs_aq_time_once(&cogs_aq, out, 3000, cogs_tick_wait) != 0) {
        cogs_aq_close(&cogs_aq);
        return 0;
    }
    cogs_aq_close(&cogs_aq);
    return 1;
}

/* The kernel's driver loader skips a driver named on /boot/cmdline as
 * `nodrv=cogs`. A boot that opted the driver out must not have timesync
 * poke the card either; an explicit --cogs-slot ignores this. */
static int cogs_nodrv(void)
{
    static const char word[] = "nodrv=cogs";
    char buf[128];
    int fd, n;
    const char *p;

    fd = open("/boot/cmdline", O_RDONLY);
    if (fd < 0)
        return 0;
    n = (int)read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    for (p = buf; *p;) {
        const char *w;
        unsigned i;
        while (*p && (unsigned char)*p <= ' ')
            ++p;
        w = p;
        while (*p && (unsigned char)*p > ' ')
            ++p;
        i = (unsigned)(p - w);
        if (i == sizeof word - 1 && memcmp(w, word, sizeof word - 1) == 0)
            return 1;
    }
    return 0;
}

/* Read the card's clock. --cogs-slot selects a slot; otherwise the
 * SYS_KSTAT op-3 map names the proven CoGS slot (cogs_open). 1 = *out set,
 * 0 = no card, driver opted out, busy lease, or no NTP clock yet: a boot
 * must neither stall nor fail on any of those. */
static int cogs_time_now(unsigned long *out)
{
    if (!cogs_slot && cogs_nodrv())
        return 0;
    return cogs_get_time(out);
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    const char *host = 0;
    unsigned port = 37;
    int want_sntp = 0, set = 0, use_cogs = 0, i;
    char spec[LAN_HOST_MAX + 16], out[40];
    unsigned char buf[48];

    for (i = 1; i < argc; ++i) {
        char *a = argv[i];
        if (strcmp(a, "--sntp-query") == 0)
            want_sntp = 1;
        else if (strcmp(a, "-s") == 0)
            set = 1;
        else if (strcmp(a, "--cogs") == 0)
            use_cogs = 1;
        else if (strcmp(a, "--cogs-slot") == 0 && i + 1 < argc) {
            long s = atol(argv[++i]);
            if (s < 1 || s > 7) {
                usage();
                return 2;
            }
            cogs_slot = (unsigned char)s;   /* --cogs-slot implies --cogs */
            use_cogs = 1;
        }
        else if (strcmp(a, "-p") == 0 && i + 1 < argc) {
            long given = atol(argv[++i]);       /* int is 16 bits (A2-992) */
            if (given < 1 || given > 65535L) {
                usage();
                return 2;
            }
            port = (unsigned)given;
        }
        else if (a[0] == '-' && a[1] != '\0') {
            usage();
            return 2;
        } else if (!host)
            host = a;
        else {
            usage();
            return 2;
        }
    }
    /* A2-1768: WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 turn the card path
     * off.  --cogs then falls back to the network NTP path when a host is
     * given (the 65C02 equivalent, for matched A/B timing), and refuses
     * with a reason when there is nothing to fall back to. */
    if (use_cogs && !maux_offload_enabled()) {
        if (!host || want_sntp) {
            fputs("timesync: --cogs is off (WOZIX_NO_OFFLOAD); give a host for network time\n",
                  stderr);
            return 1;
        }
        use_cogs = 0;
    }
    if (!host && (!use_cogs || want_sntp)) {
        usage();
        return 2;
    }

    if (want_sntp) {
        /* Build the RFC 5905 client request (no UDP transport yet: this is a
         * diagnostic so the packet builder has a call site on the guest). */
        int k;
        lan_sntp_build(buf, 0);            /* RFC 5905 allows a zero transmit ts */
        for (k = 0; k < 48; ++k)
            printf("%02X", buf[k]);
        printf("\n");
        return 0;
    }

    if (use_cogs) {
        unsigned long u;
        if (cogs_time_now(&u)) {
            if (lan_format_unix(u, 0, out, sizeof out) == 0)
                printf("%s\n", out);
            if (set && maux_settime(u) != 0) {
                fprintf(stderr, "timesync: cannot set the clock (%s)\n", strerror(errno));
                return 1;
            }
            return 0;
        }
        if (!host) {
            /* Absent card, or the card has no NTP time yet: a boot must
             * neither stall nor fail, so this is a clean no-op. */
            fprintf(stderr, "timesync: no A2CoGS clock available\n");
            return 0;
        }
        /* else fall through to the RFC 868 host. */
    }

    /* A2-1614: resolve the server over the chip first. A dotted IPv4 literal
     * is copied unchanged (no I/O); a name goes through /etc/hosts and the
     * W5100 DNS. The helper never uses the SSC, so --cogs and its card lease
     * are untouched. A name the chip cannot place keeps the gateway fallback
     * below, announced so it is not silent. */
    {
        char lit[MAUX_RESOLVE_LITERAL_MAX];
        const char *connect_host = host;

        if (maux_resolve_literal(host, lit, sizeof lit) == 0)
            connect_host = lit;
        else
            fprintf(stderr,
                    "timesync: cannot resolve %s over the chip, trying the "
                    "gateway\n", host);
        snprintf(spec, sizeof spec, "tcp://%s:%u", connect_host, port);
    }
    net_prefer_ksock(1);
    if (net_open(spec) < 0) {
        fprintf(stderr, "timesync: connect %s:%u failed (%u)\n", host, port, net_error());
        return 1;
    }
    {
        int got = 0;
        while (got < 4) {
            int r = net_read(buf + got, (unsigned)(4 - got));
            if (r < 0) {
                fprintf(stderr, "timesync: read failed (%u)\n", net_error());
                net_close();
                return 1;
            }
            if (r == 0)
                break;
            got += r;
        }
        net_close();
        if (got < 4) {
            fprintf(stderr, "timesync: short time reply (%d/4 bytes)\n", got);
            return 1;
        }
    }
    {
        unsigned long secs1900 = ((unsigned long)buf[0] << 24) |
                                 ((unsigned long)buf[1] << 16) |
                                 ((unsigned long)buf[2] << 8) |
                                 (unsigned long)buf[3];
        if (lan_format_unix(secs1900, 1, out, sizeof out) != 0) {
            fprintf(stderr, "timesync: time reply out of range\n");
            return 1;
        }
        printf("%s\n", out);
        if (set && maux_settime(secs1900 - RFC868_1970_1900) != 0) {
            fprintf(stderr, "timesync: cannot set the clock (%s)\n", strerror(errno));
            return 1;
        }
    }
    return 0;
}

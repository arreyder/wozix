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
 * network on the Apple II. A2-1390 (Phase C): the card is now talked to
 * through the owned async FIFO service (cogs_aq_submit/poll over
 * cogs_port, A2-1384) like every other Phase C caller, with the slot taken
 * from the SYS_KSTAT op-3 hardware map when the kernel proves one. A
 * missing or busy card is a fast, clean no-op for the boot path.
 */
#include <errno.h>
#include <fcntl.h>
#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <stdio.h>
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

/* --- A2CoGS card access (A2-1390: the owned async FIFO service) -------
 * The resident cogs.drv exposes no userland entry, so the card is talked
 * to over its two FIFOs -- but only through cogs_aq (submit one frame,
 * poll one event at a time), which owns the single-FIFO lease and the
 * resync. Slot discovery is the SYS_KSTAT op-3 map (maux_kstat_hw); on a
 * kernel without op 3 the read-only presence test per slot is the cue.
 * --------------------------------------------------------------------- */
static unsigned char cogs_slot;

static struct cogs_aq cogs_aq;
static struct cogs_port cogs_port;
static struct cogs_aq_xport cogs_xport;
static int cogs_aq_opened;

/* Sleep a few 60 Hz ticks between non-blocking polls (httpget's idiom),
 * so a poll loop never starves the SSC/W5100 handlers. */
static void cogs_tick_wait(void)
{
    struct maux_tickinfo tick;

    if (maux_tick(&tick) == 0)
        (void)maux_poll(0, tick.ticks + 6);
}

/* Open the owned session once. 0 = open (or already), -1 = no card, busy
 * lease or no port: every failure is the caller's cue to fall through to
 * the RFC 868 host (or, at boot, to no-op). */
static int cogs_open(void)
{
    struct maux_kstat_hw hw;
    static const unsigned char scan[7] = { 6, 3, 1, 2, 4, 5, 7 };
    unsigned i;

    if (cogs_aq_opened)
        return 0;
    if (!cogs_slot) {
        if (maux_kstat_hw(&hw) == 0) {
            int s;
            if (!maux_hw_has(&hw, MAUX_CAP_COGS))
                return -1;
            s = maux_hw_slot_of(&hw, MAUX_HW_SLOT_COGS);
            if (s < 1 || s > 7)
                return -1;
            cogs_slot = (unsigned char)s;
        } else if (errno == ENOSYS) {
            struct cogs_port probe;
            for (i = 0; i < 7; i++) {
                if (cogs_port_bind(&probe, scan[i]) == 0) {
                    cogs_slot = scan[i];
                    break;
                }
            }
            if (!cogs_slot)
                return -1;
        } else {
            return -1;
        }
    }
    if (cogs_port_bind(&cogs_port, cogs_slot) != 0)
        return -1;
    cogs_port.lease = 0;
    if (cogs_port_xport(&cogs_xport, &cogs_port) != 0)
        return -1;
    if (cogs_aq_open(&cogs_aq, &cogs_xport, &cogs_port) != 0)
        return -1;
    cogs_aq_opened = 1;
    return 0;
}

static void cogs_close(void)
{
    if (cogs_aq_opened) {
        cogs_aq_close(&cogs_aq);
        cogs_aq_opened = 0;
    }
}

/* Ask the card for a wall clock through the owned async service's shared
 * one-shot helper (A2-1426): TIME, else PREFS tz + LOCALTIME, polling with
 * the tick yielder between empty polls and closing the lease on every path.
 * 1 = *out set, 0 = no card / busy lease / no usable clock. */
static int cogs_get_time(unsigned long *out)
{
    if (cogs_open() != 0)
        return 0;
    return cogs_aq_time_once(&cogs_aq, out, 3000, cogs_tick_wait) == 0;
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
    int got;

    if (!cogs_slot && cogs_nodrv())
        return 0;
    got = cogs_get_time(out);
    cogs_close();
    return got;
}

int main(int argc, char *argv[])
{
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

    snprintf(spec, sizeof spec, "tcp://%s:%u", host, port);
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

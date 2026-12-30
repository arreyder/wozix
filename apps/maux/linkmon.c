/* linkmon -- live link dashboard for the native serial link (A2-677).
 *
 *   linkmon [-b | -1 | -n count] [-i seconds]
 *
 * Reads netd's state text (/var/run/netd.stat counters and /var/run/netd.conf
 * addresses), samples the 6551 counters with net_serial_stats(), and prints a
 * five-line 80-column dashboard once per second (or `count` times, or once
 * with -b/-1). Everything is formatted through tinyfmt.h, so linkmon.bin links
 * no printf and no stdio: it is the dashboard half of the A2-677 PPP/link work
 * and costs 0 kernel bytes.
 *
 * 0 kernel bytes: the /var/run files and net_serial_stats() already exist.
 */
#include <fcntl.h>
#include <kstat.h>
#include <net.h>
#include <unistd.h>

#include "tinyfmt.h"
#include "linkmon_core.h"

#define LM_STAT_PATH "/var/run/netd.stat"
#define LM_CONF_PATH "/var/run/netd.conf"
#define LM_TICKS_PER_S 60UL          /* maux_tick() is a 60 Hz counter */

static int streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int read_text(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY);
    int n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, (unsigned)cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

static unsigned long ticks_now(void)
{
    struct maux_tickinfo ti;

    if (maux_tick(&ti) != 0)
        return 0;
    return ti.ticks;
}

static void conf_defaults(lm_conf *c)
{
    c->ip = 0x0A4D0002u;    /* IPv4 address (packed) */
    c->mask = 0xFFFFFF00u;
    c->gw = 0x0A4D0001u;    /* IPv4 gateway (packed) */
    c->dns = 0x0A4D0001u;
    c->mtu = 576;
}

static void usage(void)
{
    tf_puts(STDERR_FILENO,
            "usage: linkmon [-b | -1 | -n count] [-i seconds]\n"
            "  default: one 80-column sample per second until interrupted\n"
            "  -b, -1:   print a single sample and exit\n"
            "  -n N:     print N samples\n"
            "  -i S:     sample every S seconds (default 1)\n");
}

static int dec_arg(const char *s, int *out)
{
    unsigned long v = 0;         /* 32-bit on the 6502, so the cap can be checked */

    if (*s == '\0')
        return 0;
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        v = v * 10UL + (unsigned long)(*s - '0');
        if (v > 1000000UL)
            return 0;
    }
    *out = (int)v;
    return 1;
}

int main(int argc, char **argv)
{
    char statbuf[512], confbuf[256];
    lm_stat prev, now;
    lm_conf conf;
    lm_serial ser;
    lm_rates rates;
    int count = -1, interval = 1, i, have_prev = 0;
    unsigned long prev_ticks = 0;

    for (i = 1; i < argc; i++) {
        if (streq(argv[i], "-b") || streq(argv[i], "-1")) {
            count = 1;
        } else if (streq(argv[i], "-n") && i + 1 < argc) {
            if (!dec_arg(argv[++i], &count)) {
                usage();
                return 2;
            }
        } else if (streq(argv[i], "-i") && i + 1 < argc) {
            if (!dec_arg(argv[++i], &interval) || interval < 1) {
                usage();
                return 2;
            }
        } else if (streq(argv[i], "-h") || streq(argv[i], "--help")) {
            usage();
            return 0;
        } else {
            usage();
            return 2;
        }
    }

    for (i = 0; count < 0 || i < count; i++) {
        unsigned long t = ticks_now();
        unsigned long uptime = t / LM_TICKS_PER_S;
        unsigned irq = 0, ovr = 0, drp = 0;
        int sn, cn;

        now.rx_packets = now.tx_packets = 0;
        now.rx_bytes = now.tx_bytes = 0;
        now.crc_errors = now.oversize = 0;
        now.vj_compressed = now.vj_uncompressed = 0;
        sn = read_text(LM_STAT_PATH, statbuf, (int)sizeof statbuf);
        if (sn > 0)
            lm_stat_parse(statbuf, sn, &now);

        conf_defaults(&conf);
        cn = read_text(LM_CONF_PATH, confbuf, (int)sizeof confbuf);
        if (cn > 0)
            (void)lm_conf_parse(confbuf, cn, &conf);

        if (net_serial_stats(&irq, &ovr, &drp) == 0) {
            ser.irqs = irq;
            ser.overruns = ovr;
            ser.drops = drp;
        } else {
            ser.irqs = ser.overruns = ser.drops = 0;
        }

        rates.rx_bps = rates.tx_bps = 0;
        rates.rx_pps = rates.tx_pps = 0;
        rates.vj_ratio_pct = 0;
        rates.valid = 0;
        if (have_prev) {
            unsigned long dt_ms = (t - prev_ticks) * 1000UL / LM_TICKS_PER_S;
            lm_rates_compute(&now, &prev, dt_ms, &rates);
        }

        if (lm_render(STDOUT_FILENO, &conf, &now, &rates, &ser,
                      sn > 0, uptime) != 0)
            return 1;

        prev = now;
        prev_ticks = t;
        have_prev = 1;
        if (count < 0 || i + 1 < count)
            sleep((unsigned)interval);
    }
    return 0;
}

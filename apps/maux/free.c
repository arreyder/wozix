/* free -- display RamWorks aux-bank and SYS_POOL memory accounting
 *   free [-b | -k | -m]
 * Reports measured kernel bank counts from SYS_KSTAT (patch 0008). Each
 * Apple IIe RamWorks aux bank is 64 KiB physical (46 KiB $0800-$BEFF main
 * process window + 12 KiB $D000-$FEFF LC RAM). */

#include "cli_help.h"
#include <errno.h>
#include <kstat.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "free_core.h"

/* A2-1779: whole report rendered into one static buffer, one write().
 * The printf("%10lu") per field re-parsed its format per number and
 * ministdio flushed per call; fields now render with pair-table
 * digits at the same width 10. */
static const char fr_dec2[201] =
    "00010203040506070809"
    "10111213141516171819"
    "20212223242526272829"
    "30313233343536373839"
    "40414243444546474849"
    "50515253545556575859"
    "60616263646566676869"
    "70717273747576777879"
    "80818283848586878889"
    "90919293949596979899";
static char fr_buf[512];
static unsigned fr_len;

static void fr_ch(char c)
{
    if (fr_len == sizeof fr_buf) {
        if (write(1, fr_buf, fr_len) < 0) {}
        fr_len = 0;
    }
    fr_buf[fr_len++] = c;
}

static void fr_str(const char *s)
{
    while (*s)
        fr_ch(*s++);
}

static void fr_u(unsigned long v)   /* right-aligned in width 10 */
{
    char d[20];
    int nd = 0, pad;
    if (v == 0) {
        d[nd++] = '0';
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v - q * 100UL);
            d[nd++] = fr_dec2[r * 2 + 1];
            d[nd++] = fr_dec2[r * 2];
            v = q;
        }
        if (v >= 10UL) {
            unsigned r = (unsigned)v;
            d[nd++] = fr_dec2[r * 2 + 1];
            d[nd++] = fr_dec2[r * 2];
        } else {
            d[nd++] = (char)('0' + (int)v);
        }
    }
    pad = 10 - nd;
    while (pad-- > 0)
        fr_ch(' ');
    while (nd > 0)
        fr_ch(d[--nd]);
}

/* right-aligned string in width 10 (printf %10s) */
static void fr_u_str(const char *s)
{
    unsigned n = (unsigned)strlen(s);
    while (n < 10) {
        fr_ch(' ');
        ++n;
    }
    fr_str(s);
}

/* plain unsigned decimal, no padding (printf %u) */
static void fr_u_plain(unsigned long v)
{
    char d[20];
    int nd = 0;
    if (v == 0) {
        d[nd++] = '0';
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v - q * 100UL);
            d[nd++] = fr_dec2[r * 2 + 1];
            d[nd++] = fr_dec2[r * 2];
            v = q;
        }
        if (v >= 10UL) {
            unsigned r = (unsigned)v;
            d[nd++] = fr_dec2[r * 2 + 1];
            d[nd++] = fr_dec2[r * 2];
        } else {
            d[nd++] = (char)('0' + (int)v);
        }
    }
    while (nd > 0)
        fr_ch(d[--nd]);
}

static void fr_flush(void)
{
    if (fr_len) {
        if (write(1, fr_buf, fr_len) < 0) {}
        fr_len = 0;
    }
}

static void print_val(unsigned long kb, char unit)
{
    if (unit == 'b')
        fr_u(kb * 1024UL);
    else if (unit == 'm')
        fr_u(kb / 1024UL);
    else
        fr_u(kb);
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: free [-b|-k|-m]\n");
        return 0;
    }
    struct maux_kstat_sys ks;
    char unit = 'k';
    int c;
    unsigned proc_total, proc_used, proc_free, proc_lazy;
    unsigned pool_total, pool_used, pool_free;
    unsigned long tot_kb, used_kb, free_kb, lazy_kb, avail_kb;

    while ((c = getopt(argc, argv, "bkm")) != -1) {
        switch (c) {
        case 'b': unit = 'b'; break;
        case 'k': unit = 'k'; break;
        case 'm': unit = 'm'; break;
        default:
            fprintf(stderr, "usage: free [-b|-k|-m]\n");
            return 1;
        }
    }

    if (maux_kstat_sys(&ks) < 0) {
        fprintf(stderr, "free: SYS_KSTAT unavailable (%s)\n", strerror(errno));
        return 1;
    }

    proc_total = (ks.banks_total > ks.pool_total)
                     ? (unsigned)(ks.banks_total - ks.pool_total) : 0;
    proc_free = ks.banks_free;
    proc_lazy = ks.banks_lazy;
    proc_used = (proc_total > proc_free + proc_lazy)
                    ? (proc_total - proc_free - proc_lazy) : 0;

    pool_total = ks.pool_total;
    pool_free = ks.pool_free;
    pool_used = (pool_total > pool_free) ? (pool_total - pool_free) : 0;

    fr_len = 0;
    fr_str("              ");
    fr_u_str("total"); fr_ch(' ');
    fr_u_str("used"); fr_ch(' ');
    fr_u_str("free"); fr_ch(' ');
    fr_u_str("cached"); fr_ch(' ');
    fr_u_str("available");
    fr_ch('\n');

    tot_kb = (unsigned long)proc_total * 64UL;
    used_kb = (unsigned long)proc_used * 64UL;
    free_kb = (unsigned long)proc_free * 64UL;
    lazy_kb = (unsigned long)proc_lazy * 64UL;
    avail_kb = free_kb + lazy_kb;

    fr_str("ProcBanks:");
    print_val(tot_kb, unit);  fr_ch(' ');
    print_val(used_kb, unit); fr_ch(' ');
    print_val(free_kb, unit); fr_ch(' ');
    print_val(lazy_kb, unit); fr_ch(' ');
    print_val(avail_kb, unit);
    fr_str("  (");
    fr_u_plain(proc_used);
    fr_ch('/');
    fr_u_plain(proc_total);
    fr_str(" banks)\n");

    fr_str("DataPool: ");
    print_val((unsigned long)pool_total * 64UL, unit); fr_ch(' ');
    print_val((unsigned long)pool_used * 64UL, unit);  fr_ch(' ');
    print_val((unsigned long)pool_free * 64UL, unit);  fr_ch(' ');
    print_val(0UL, unit);                              fr_ch(' ');
    print_val((unsigned long)pool_free * 64UL, unit);
    fr_str("  (");
    fr_u_plain(pool_used);
    fr_ch('/');
    fr_u_plain(pool_total);
    fr_str(" banks)\n");

    fr_str(FREE_MAINRAM_LINE);
    fr_str("Kernel:   OFT ");
    fr_u_plain(ks.oft_used);
    fr_ch('/');
    fr_u_plain(ks.oft_max);
    fr_str(" open, Pipes ");
    fr_u_plain(ks.pipes_used);
    fr_ch('/');
    fr_u_plain(ks.pipes_max);
    fr_str(" active\n");
    fr_flush();
    return 0;
}

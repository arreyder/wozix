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

static void print_val(unsigned long kb, char unit)
{
    if (unit == 'b')
        printf("%10lu", kb * 1024UL);
    else if (unit == 'm')
        printf("%10lu", kb / 1024UL);
    else
        printf("%10lu", kb);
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

    printf("              %10s %10s %10s %10s %10s\n",
           "total", "used", "free", "cached", "available");

    tot_kb = (unsigned long)proc_total * 64UL;
    used_kb = (unsigned long)proc_used * 64UL;
    free_kb = (unsigned long)proc_free * 64UL;
    lazy_kb = (unsigned long)proc_lazy * 64UL;
    avail_kb = free_kb + lazy_kb;

    fputs("ProcBanks:", stdout);
    print_val(tot_kb, unit);  putchar(' ');
    print_val(used_kb, unit); putchar(' ');
    print_val(free_kb, unit); putchar(' ');
    print_val(lazy_kb, unit); putchar(' ');
    print_val(avail_kb, unit);
    printf("  (%u/%u banks)\n", proc_used, proc_total);

    fputs("DataPool: ", stdout);
    print_val((unsigned long)pool_total * 64UL, unit); putchar(' ');
    print_val((unsigned long)pool_used * 64UL, unit);  putchar(' ');
    print_val((unsigned long)pool_free * 64UL, unit);  putchar(' ');
    print_val(0UL, unit);                              putchar(' ');
    print_val((unsigned long)pool_free * 64UL, unit);
    printf("  (%u/%u banks)\n", pool_used, pool_total);

    printf("MainRAM:  64 KiB fixed (kernel flat + ProDOS MLI + video/io)\n");
    printf("Kernel:   OFT %u/%u open, Pipes %u/%u active\n",
           (unsigned)ks.oft_used, (unsigned)ks.oft_max,
           (unsigned)ks.pipes_used, (unsigned)ks.pipes_max);
    return 0;
}

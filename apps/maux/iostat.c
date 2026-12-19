/* iostat -- report measured CPU, ProDOS MLI I/O, pipe I/O, and block devices
 *   iostat [delay [count]]
 * All counters are measured directly from SYS_KSTAT (patch 0008) and
 * SYS_DEVLIST (stock maux 1.0). */
#include <errno.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char *argv[])
{
    unsigned delay = 0, count = 1, iter = 0;
    struct maux_kstat_sys prev, cur;
    int have_prev = 0, ndev, i;
    unsigned char devs[16];

    if (argc >= 2) {
        delay = (unsigned)atoi(argv[1]);
        if (delay == 0) delay = 1;
        count = (argc >= 3) ? (unsigned)atoi(argv[2]) : 0;
    }

    ndev = maux_devlist(devs, sizeof devs);
    printf("Wozix 65C02  (ProDOS block devices:");
    if (ndev > 0) {
        for (i = 0; i < ndev; ++i) {
            unsigned slot = (devs[i] >> 4) & 7;
            unsigned drv = ((devs[i] >> 7) & 1) + 1;
            printf(" /dev/s%ud%u", slot, drv);
        }
    } else {
        fputs(" none", stdout);
    }
    puts(")\n");

    for (;;) {
        unsigned long dt, didle, dkern, drd, dwr, dprd, dpwr;
        unsigned long secs;
        unsigned us_p = 0, sy_p = 0, id_p = 0;

        if (maux_kstat_sys(&cur) < 0) {
            fprintf(stderr, "iostat: SYS_KSTAT unavailable (%s)\n", strerror(errno));
            return 1;
        }
        if (have_prev) {
            dt = cur.ticks - prev.ticks;
            didle = cur.idle_ticks - prev.idle_ticks;
            dkern = cur.kern_ticks - prev.kern_ticks;
            drd = cur.mli_reads - prev.mli_reads;
            dwr = cur.mli_writes - prev.mli_writes;
            dprd = cur.pipe_reads - prev.pipe_reads;
            dpwr = cur.pipe_writes - prev.pipe_writes;
        } else {
            dt = cur.ticks;
            didle = cur.idle_ticks;
            dkern = cur.kern_ticks;
            drd = cur.mli_reads;
            dwr = cur.mli_writes;
            dprd = cur.pipe_reads;
            dpwr = cur.pipe_writes;
        }
        if (dt > 0) {
            unsigned long busy = (dt > didle) ? (dt - didle) : 0;
            unsigned long dus = (busy > dkern) ? (busy - dkern) : 0;
            us_p = (unsigned)((dus * 100UL) / dt);
            sy_p = (unsigned)((dkern * 100UL) / dt);
            id_p = (unsigned)((didle * 100UL) / dt);
        }
        secs = dt / 60UL;
        if (secs == 0) secs = 1;

        printf("avg-cpu(meas):  %%user %3u   %%sys %3u   %%idle %3u  (%lu ticks)\n",
               us_p, sy_p, id_p, dt);
        printf("%-12s %8s %8s %8s %8s  %s\n",
               "Subsystem", "reads", "writes", "ops/s", "active", "notes");
        printf("%-12s %8lu %8lu %8lu %4u/%-3u  ProDOS MLI file I/O\n",
               "prodos-mli", drd, dwr, (drd + dwr) / secs,
               (unsigned)cur.oft_used, (unsigned)cur.oft_max);
        printf("%-12s %8lu %8lu %8lu %4u/%-3u  kernel ring pipes\n\n",
               "ipc-pipe", dprd, dpwr, (dprd + dpwr) / secs,
               (unsigned)cur.pipes_used, (unsigned)cur.pipes_max);
        fflush(stdout);

        prev = cur;
        have_prev = 1;
        ++iter;
        if (count > 0 && iter >= count)
            break;
        sleep(delay);
    }
    return 0;
}

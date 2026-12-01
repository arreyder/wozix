/* vmstat -- report RamWorks memory, IPC, I/O, scheduler, and CPU statistics
 *   vmstat [delay [count]]
 * First line shows cumulative counts since boot; subsequent lines show
 * interval deltas measured via SYS_KSTAT (patch 0008). */
#include <errno.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void count_procs(unsigned *r_out, unsigned *b_out)
{
    unsigned r = 0, b = 0;
    unsigned char slot;
    struct maux_pstat ps;
    for (slot = 0; slot < MAUX_PCB_MAX; ++slot) {
        if (maux_pstat(slot, &ps) == 0 && ps.state != MAUX_PCB_UNUSED) {
            if (ps.state == MAUX_PCB_RUNNING || ps.state == MAUX_PCB_RUNNABLE)
                ++r;
            else if (ps.state == MAUX_PCB_BLOCKED)
                ++b;
        }
    }
    *r_out = r;
    *b_out = b;
}

int main(int argc, char *argv[])
{
    unsigned delay = 0, count = 1, iter = 0;
    struct maux_kstat_sys prev, cur;
    int have_prev = 0;

    if (argc >= 2) {
        delay = (unsigned)atoi(argv[1]);
        if (delay == 0) delay = 1;
        count = (argc >= 3) ? (unsigned)atoi(argv[2]) : 0;
    }

    printf("procs -----------memory(KiB)---------- ------io------ ----system---- ----cpu----\n");
    printf(" r  b   free  cache   pool   used    rd   wr  prd  pwr   in    cs    sy us sy id\n");

    for (;;) {
        unsigned r = 0, b = 0;
        unsigned proc_tot, proc_used;
        unsigned long dt, didle, dkern, dsw, dsys, drd, dwr, dprd, dpwr;
        unsigned us_p = 0, sy_p = 0, id_p = 0;

        if (maux_kstat_sys(&cur) < 0) {
            fprintf(stderr, "vmstat: SYS_KSTAT unavailable (%s)\n", strerror(errno));
            return 1;
        }
        count_procs(&r, &b);

        if (have_prev) {
            dt = cur.ticks - prev.ticks;
            didle = cur.idle_ticks - prev.idle_ticks;
            dkern = cur.kern_ticks - prev.kern_ticks;
            dsw = cur.switches - prev.switches;
            dsys = cur.syscalls - prev.syscalls;
            drd = cur.mli_reads - prev.mli_reads;
            dwr = cur.mli_writes - prev.mli_writes;
            dprd = cur.pipe_reads - prev.pipe_reads;
            dpwr = cur.pipe_writes - prev.pipe_writes;
        } else {
            dt = cur.ticks;
            didle = cur.idle_ticks;
            dkern = cur.kern_ticks;
            dsw = cur.switches;
            dsys = cur.syscalls;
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

        proc_tot = (cur.banks_total > cur.pool_total)
                       ? (unsigned)(cur.banks_total - cur.pool_total) : 0;
        proc_used = (proc_tot > (unsigned)cur.banks_free + (unsigned)cur.banks_lazy)
                        ? (proc_tot - cur.banks_free - cur.banks_lazy) : 0;

        printf("%2u %2u %6lu %6lu %6lu %6lu %5lu %4lu %4lu %4lu %4lu %5lu %5lu %2u %2u %2u\n",
               r, b,
               (unsigned long)cur.banks_free * 64UL,
               (unsigned long)cur.banks_lazy * 64UL,
               (unsigned long)cur.pool_free * 64UL,
               (unsigned long)proc_used * 64UL,
               drd, dwr, dprd, dpwr,
               dt, dsw, dsys,
               us_p, sy_p, id_p);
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

/* who_proc.h -- the live process table for who and w (A2-876). Target only. */
#ifndef MAUX_WHO_PROC_H
#define MAUX_WHO_PROC_H

#include <kstat.h>

#include "who_core.h"

/* Every process that is not free or a zombie. CPU ticks need SYS_KSTAT;
 * without it they read 0. */
static int wc_load(struct wc_proc *out)
{
    unsigned char slot;
    int n = 0;

    for (slot = 0; slot < WC_MAX; slot++) {
        struct maux_pstat s;
        struct maux_kstat_proc k;

        if (maux_pstat(slot, &s) || s.state == MAUX_PCB_UNUSED ||
            s.state == MAUX_PCB_ZOMBIE)
            continue;
        out[n].slot = slot;
        out[n].pid = s.pid;
        out[n].parent = s.parent;
        out[n].cpu = maux_kstat_proc(slot, &k) ? 0 : k.cpu_ticks;
        n++;
    }
    return n;
}

#endif

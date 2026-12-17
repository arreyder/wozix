/* uptime -- show system uptime, timer mode, process counts, and measured CPU%
 *   uptime [-p]
 * Uses SYS_KSTAT (patch 0008) when available for measured user/sys/idle CPU
 * ticks; falls back cleanly to SYS_TICK + SYS_PSTAT on stock maux 1.0. */

#include "cli_help.h"
#include <kstat.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char *timer_name(unsigned char m)
{
    switch (m) {
    case 1: return "mouse-vbl";
    case 2: return "mb-via";
    case 3: return "coop";
    default: return "none";
    }
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: uptime [-p]\n");
        return 0;
    }
    struct maux_kstat_sys ks;
    struct maux_tickinfo ti;
    struct maux_pstat ps;
    int have_kstat, pretty = 0, c;
    unsigned long ticks, sec, mins, hrs, days;
    unsigned nproc = 0, nrun = 0;
    unsigned char slot;

    while ((c = getopt(argc, argv, "p")) != -1) {
        switch (c) {
        case 'p': pretty = 1; break;
        default:
            fprintf(stderr, "usage: uptime [-p]\n");
            return 1;
        }
    }

    have_kstat = (maux_kstat_sys(&ks) == 0);
    if (have_kstat) {
        ticks = ks.ticks;
    } else if (maux_tick(&ti) == 0) {
        ticks = ti.ticks;
        ks.timer_mode = ti.mode;
    } else {
        ticks = 0;
        ks.timer_mode = 0;
    }

    for (slot = 0; slot < MAUX_PCB_MAX; ++slot) {
        if (maux_pstat(slot, &ps) == 0 && ps.state != MAUX_PCB_UNUSED) {
            ++nproc;
            if (ps.state == MAUX_PCB_RUNNING || ps.state == MAUX_PCB_RUNNABLE)
                ++nrun;
        }
    }

    sec = ticks / 60UL;
    days = sec / 86400UL;
    sec %= 86400UL;
    hrs = sec / 3600UL;
    sec %= 3600UL;
    mins = sec / 60UL;
    sec %= 60UL;

    if (pretty) {
        fputs("up ", stdout);
        if (days) printf("%lu day%s, ", days, days == 1 ? "" : "s");
        if (hrs) printf("%lu hour%s, ", hrs, hrs == 1 ? "" : "s");
        printf("%lu min, %lu sec\n", mins, sec);
        return 0;
    }

    printf(" up ");
    if (days)
        printf("%lu day%s, ", days, days == 1 ? "" : "s");
    printf("%02lu:%02lu:%02lu,  %u procs (%u runnable),  timer: %s",
           hrs, mins, sec, nproc, nrun, timer_name(ks.timer_mode));

    if (have_kstat && ks.ticks > 0) {
        unsigned long id = ks.idle_ticks;
        unsigned long sy = ks.kern_ticks;
        unsigned long busy = (ks.ticks > id) ? (ks.ticks - id) : 0;
        unsigned long us = (busy > sy) ? (busy - sy) : 0;
        unsigned us_p = (unsigned)((us * 100UL) / ks.ticks);
        unsigned sy_p = (unsigned)((sy * 100UL) / ks.ticks);
        unsigned id_p = (unsigned)((id * 100UL) / ks.ticks);
        printf(",  cpu(meas): %u%% us, %u%% sy, %u%% id", us_p, sy_p, id_p);
    }
    putchar('\n');
    return 0;
}

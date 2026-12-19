/* utime -- time a command with measured SYS_KSTAT counters (A2-631).
 *
 *   utime <cmd> [args...]
 *
 * Snapshots SYS_KSTAT op 0, runs <cmd> through maux_spawn(), waits for it with
 * maux_wait() (the SDK's wait primitive: there is no POSIX waitpid here --
 * maux has no exec(), so spawn runs the program as a real child and this is
 * how its exit status comes back), snapshots again, and prints the delta to
 * stderr so the child's stdout is untouched. Exits with the child's status.
 *
 * 0 kernel bytes: SYS_KSTAT op 0 already exists (kernel patch 0008) and this
 * tool only reads it.
 */
#include <errno.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "obs_core.h"

/* Copy the kernel struct (unsigned long = 32-bit on llvm-mos) into the fixed
 * widths the core does arithmetic in. 0 ok, -1 if SYS_KSTAT is unavailable. */
static int obs_snapshot(obs_snap *o)
{
    struct maux_kstat_sys k;

    if (maux_kstat_sys(&k) < 0)
        return -1;
    memset(o, 0, sizeof *o);
    o->ticks = (uint32_t)k.ticks;
    o->idle = (uint32_t)k.idle_ticks;
    o->kern = (uint32_t)k.kern_ticks;
    o->switches = (uint32_t)k.switches;
    o->syscalls = (uint32_t)k.syscalls;
    o->mli_reads = (uint32_t)k.mli_reads;
    o->mli_writes = (uint32_t)k.mli_writes;
    o->pipe_reads = (uint32_t)k.pipe_reads;
    o->pipe_writes = (uint32_t)k.pipe_writes;
    o->spawns = (uint16_t)k.spawns;
    o->forks = (uint16_t)k.forks;
    o->banks_total = k.banks_total;
    o->banks_free = k.banks_free;
    o->banks_lazy = k.banks_lazy;
    o->pool_total = k.pool_total;
    o->pool_free = k.pool_free;
    o->oft_used = k.oft_used;
    o->oft_max = k.oft_max;
    o->pipes_used = k.pipes_used;
    o->pipes_max = k.pipes_max;
    o->timer_mode = k.timer_mode;
    return 0;
}

int main(int argc, char *argv[])
{
    obs_snap before, after;
    unsigned char st = 0;
    int have_k = 0, pid, rc;

    if (argc < 2) {
        fprintf(stderr, "usage: utime <cmd> [args...]\n");
        return 2;
    }
    have_k = (obs_snapshot(&before) == 0);

    pid = maux_spawn(argv[1], &argv[1], 0, maux_environ);
    if (pid < 0) {
        fprintf(stderr, "utime: cannot run %s: %s\n", argv[1], strerror(errno));
        return 127;
    }
    if (maux_wait(&st) < 0) {
        fprintf(stderr, "utime: wait failed: %s\n", strerror(errno));
        return 127;
    }

    if (have_k && obs_snapshot(&after) == 0) {
        char buf[512];

        obs_utime_report(buf, sizeof buf, &before, &after,
                         obs_delta(after.ticks, before.ticks), (uint32_t)st);
        fputs(buf, stderr);
    } else {
        fprintf(stderr, "utime: SYS_KSTAT unavailable; no measured counters "
                        "for this run (child status %u)\n", (unsigned)st);
    }

    rc = (int)st;
    if (rc >= 0x80)                 /* killed: report the raw status byte */
        return 128 + (rc & 0x7F);
    return rc;
}

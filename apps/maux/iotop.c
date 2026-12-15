/* iotop -- live and batch I/O / kernel / per-process monitor (A2-631, A2-633).
 *
 *   iotop [-d secs] [-n count] [-b] [-p]
 *
 * Samples SYS_KSTAT op 0 on a fixed interval and reports per-second deltas:
 * ProDOS MLI reads/writes, pipe reads/writes, syscalls, context switches, the
 * CPU split, and the RamWorks bank pool. It then samples op 1 for every live
 * PCB slot and prints a per-process table: state, bank, %CPU over the interval,
 * cumulative CPU, the interval's CPU delta, open fds, brk pages and wait
 * channel -- every field op 1 actually carries. **op 1 has no per-process
 * syscall counter**, so none is shown; syscalls are the system-wide counter's
 * business, and no field is invented.
 *
 * Interactive mode refreshes a fixed screen with ANSI/VT100 (the same CSI set
 * sysmon(1) uses, since the maux console supports only ESC[2J ESC[H and
 * ESC[r;cH); `-b` prints plain lines for redirection. `-n count` stops after
 * count samples; interactive mode also ends on ^C (maux_poll reports it as
 * EINTR). `-p` hides the per-process table.
 *
 * Console stdin cannot be polled in maux (maux_poll on fd 0 fails EINVAL, as
 * sysmon.c documents), so a `q` key is honoured only when a non-blocking read
 * happens to succeed; ^C and -n are the reliable exits.
 *
 * 0 kernel bytes: SYS_KSTAT op 0 and op 1 already exist (kernel patch 0008).
 */
#include <errno.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "obs_core.h"

#define ROW_HOME "\033[H"
#define PROCS_INTERACTIVE 20u   /* keep the frame inside 24 lines */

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
    o->banks_total = k.banks_total;
    o->banks_free = k.banks_free;
    o->banks_lazy = k.banks_lazy;
    o->pool_total = k.pool_total;
    o->pool_free = k.pool_free;
    o->oft_used = k.oft_used;
    o->oft_max = k.oft_max;
    o->pipes_used = k.pipes_used;
    o->pipes_max = k.pipes_max;
    return 0;
}

/* Sample every live PCB slot through SYS_KSTAT op 1. A slot with pid 0 or
 * state UNUSED is not a process. 0 means op 1 is unavailable. A2-1103: the
 * op-2 mask skips the free slots first; without it every slot is probed. */
static unsigned obs_proc_sample(obs_proc *out)
{
    struct maux_kstat_mask m;
    int have_mask = (maux_kstat_mask(&m) == 0);
    unsigned n = 0, slot;

    for (slot = 0; slot < OBS_PROC_MAX; ++slot) {
        struct maux_kstat_proc k;

        if (have_mask && !maux_kstat_live(&m, (unsigned char)slot))
            continue;
        if (maux_kstat_proc((unsigned char)slot, &k) < 0)
            return 0;
        if (k.pid == 0 || k.state == MAUX_PCB_UNUSED)
            continue;
        memset(&out[n], 0, sizeof out[n]);
        out[n].pid = k.pid;
        out[n].state = k.state;
        out[n].bank = k.bank;
        out[n].parent = k.parent;
        out[n].wchan = k.wchan;
        out[n].brk_pages = k.brk_pages;
        out[n].open_fds = k.open_fds;
        out[n].cpu_ticks = (uint32_t)k.cpu_ticks;
        ++n;
    }
    return n;
}

/* One rendered sample: the formatter lives in obs_core.h so the host test
 * asserts the exact text the target prints. */
static void obs_sample_row(char *buf, unsigned cap, const obs_snap *a, const obs_snap *b, int first)
{
    obs_iotop_row(buf, cap, a, b, first);
}

/* Factored for the host test (A2-640): the test links this TU with stubbed
 * SYS_KSTAT and calls iotop_run() directly, asserting the exact batch
 * output for -b -n 1/2/3. The target still enters through main below. */
/* The one diagnostic for a SYS_KSTAT sample that fails mid-run (A2-644:
 * the pre-loop sample and the in-loop one printed the same block twice). */
static int obs_snap_gone(int err)
{
    char num[12];

    fputs("iotop: SYS_KSTAT went away (errno ", stderr);
    obs_fmt_u32(num, sizeof num, (uint32_t)err);
    fputs(num, stderr);
    fputs(")\n", stderr);
    return 1;
}

int iotop_run(int argc, char *argv[])
{
    unsigned long secs = 1;
    uint32_t count = 0, iter = 0;
    char num[12];
    int batch = 0, no_proc = 0;
    obs_snap prev, cur;
    obs_proc procs[OBS_PROC_MAX], sample[OBS_PROC_MAX];
    unsigned nproc = 0;
    int i;

    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "-b") == 0) {
            batch = 1;
        } else if (strcmp(a, "-p") == 0) {
            no_proc = 1;
        } else if (strcmp(a, "-d") == 0 && i + 1 < argc) {
            uint32_t v;
            if (obs_parse_pos(argv[++i], &v) != 0) {
                fputs("iotop: -d needs a positive whole number of seconds\n", stderr);
                return 2;
            }
            secs = v;
        } else if (strcmp(a, "-n") == 0 && i + 1 < argc) {
            if (obs_parse_pos(argv[++i], &count) != 0) {
                fputs("iotop: -n needs a positive sample count\n", stderr);
                return 2;
            }
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            fputs("usage: iotop [-d secs] [-n count] [-b] [-p]\n", stderr);
            return 0;
        } else {
            fputs("iotop: unknown argument: ", stderr);
            fputs(a, stderr);
            fputs("\nusage: iotop [-d secs] [-n count] [-b] [-p]\n", stderr);
            return 2;
        }
    }

    if (obs_snapshot(&prev) < 0) {
        fputs("iotop: SYS_KSTAT unavailable (errno ", stderr);
        obs_fmt_u32(num, sizeof num, (uint32_t)errno);
        fputs(num, stderr);
        fputs("); no counters to show\n", stderr);
        return 1;
    }
    /* A2-640 F1: snapshot cur before the first sample. The loop only
     * snapshots cur from the second iteration on, so without this the
     * first row (and, via prev = cur, the second) read uninitialised
     * stack. The first row keeps showing since-boot totals (A2-631). */
    if (obs_snapshot(&cur) < 0)
        return obs_snap_gone(errno);
    if (!batch)
        fputs("\033[2J\033[H", stdout);

    for (;;) {
        /* Reuse the sample buffer for process rows and the footer. */
        char table[640];
        uint32_t window;

        if (iter > 0) {
            unsigned long dl = prev.ticks + (unsigned long)(secs * OBS_HZ);
            int r = maux_poll(0, dl);

            if (r < 0 && errno == EINTR) {           /* ^C ends interactive */
                if (!batch)
                    putchar('\n');
                return 0;
            }
            if (r < 0)                                /* no SYS_POLL: sleep */
                sleep((unsigned)secs);
        }
        if (iter > 0 && obs_snapshot(&cur) < 0)
            return obs_snap_gone(errno);

        window = (iter == 0) ? cur.ticks : obs_delta(cur.ticks, prev.ticks);
        obs_sample_row(table, sizeof table, &prev, &cur, iter == 0 ? 1 : 0);
        if (batch || iter == 0) {
            fputs(table, stdout);
        } else {
            fputs(ROW_HOME, stdout);
            fputs(table, stdout);
        }

        if (!no_proc) {
            unsigned ncur = obs_proc_sample(sample);

            if (ncur > 0) {
                unsigned i, shown;
                /* Preserve the original table's output limit. */
                unsigned remaining = 4096u - sizeof OBS_PROC_HEADER;
                nproc = obs_proc_diff(procs, nproc, sample, ncur);
                obs_proc_sort(procs, nproc);
                shown = !batch && nproc > PROCS_INTERACTIVE ? PROCS_INTERACTIVE : nproc;
                fputs(OBS_PROC_HEADER, stdout);
                for (i = 0; i < shown && remaining; ++i) {
                    unsigned cap = remaining < 95u ? remaining + 1u : 96u;
                    remaining -= obs_proc_row(table, cap, &procs[i], window);
                    fputs(table, stdout);
                }
                if (remaining) {
                    unsigned cap = remaining < sizeof table ? remaining + 1u : sizeof table;
                    obs_proc_footer(table, 0, cap, nproc, shown);
                    fputs(table, stdout);
                }
            } else {
                fputs("  (SYS_KSTAT op 1 unavailable: no per-process table)\n", stdout);
            }
        }
        fflush(stdout);

        prev = cur;
        if (++iter == count)
            return 0;
        if (count == 0 && !batch) {
            /* best-effort `q`: console polling always fails, but a reader may
             * still deliver a byte. Never blocks (the fd is non-blocking when
             * the console supports it); ignore everything else. */
            char c;
            if (read(0, &c, 1) == 1 && (c == 'q' || c == 'Q'))
                return 0;
        }
    }
}

#ifndef IOTOP_TEST_MAIN
int main(int argc, char *argv[])
{
    return iotop_run(argc, argv);
}
#endif

/* sysmon: text-mode system utilization screensaver (M6 workstation).
 *
 * Renders an 80-column live dashboard from SYS_KSTAT (patch 0008): CPU busy
 * bar, scheduler switches bar, RamWorks bank bar, process count, uptime.
 * The dashboard's top-left corner drifts every 10 s inside the 80x24 screen
 * (CRT burn-in protection). Console stdin cannot be polled (maux_poll on fd 0
 * always fails EINVAL), so pacing uses maux_poll(0, dl) and interactive mode
 * exits 0 on SIGINT (^C). -n <frames> renders exactly N frames (for
 * deterministic MAME runs) and exits 0; it never reads stdin. Without
 * SYS_KSTAT the tool prints status=NOKSTAT and exits 0 (fail-soft:
 * dashboards must never break a login session).
 */

#include "cli_help.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kstat.h>
#include <maux.h>

#include "sysmon_common.h"
#include "tui_diff.h"

#define BAR_W 40
#define SCHED_FULL 120          /* switches/sec that fills the sched bar */
#define SAMPLE_TICKS 60         /* ~1 s sampling window at 60 Hz */

static int nprocs(void)
{
    struct maux_kstat_proc p;
    struct maux_kstat_mask m;
    unsigned char slot;
    int n = 0;

    /* A2-1103: one op-2 scan answers what 48 op-1 calls did; keep
     * the per-slot scan for kernels without the op. */
    if (maux_kstat_mask(&m) == 0)
        return m.count;
    for (slot = 0; slot < MAUX_PCB_MAX; slot++) {
        if (maux_kstat_proc(slot, &p) != 0)
            break;              /* slot table exhausted */
        if (p.state != MAUX_PCB_UNUSED)
            ++n;
    }
    return n;
}

static void render(const struct maux_kstat_sys *a, const struct maux_kstat_sys *b,
                   int nproc, int row, int col)
{
    unsigned long idle0 = a->idle_ticks, tot0 = a->ticks;
    unsigned long idle1 = b->idle_ticks, tot1 = b->ticks;
    unsigned long busy, tot, sw;
    char bar[BAR_W + 1], up[16];
    int cpu, sched, mem;

    tot = tot1 > tot0 ? tot1 - tot0 : 1;
    busy = tot > (idle1 > idle0 ? idle1 - idle0 : 0) ?
           tot - (idle1 > idle0 ? idle1 - idle0 : 0) : 0;
    cpu = (int)((busy * 100UL) / tot);
    sw = b->switches >= a->switches ? (unsigned long)(b->switches - a->switches) : 0;
    /* switches counted over the sample window: scale to per-second. */
    if (tot > 0)
        sw = (sw * 60UL) / tot;
    sched = sw > SCHED_FULL ? 100 : (int)((sw * 100UL) / SCHED_FULL);
    mem = b->banks_total > 0 ?
          (int)(((unsigned)(b->banks_total - b->banks_free) * 100u) / (unsigned)b->banks_total) : 0;

    sysmon_uptime(b->ticks, up, sizeof up);

    /* A2-1082: format all four rows, then emit only rows whose content (or
     * the dashboard origin, via tui_diff_begin) changed since the last
     * frame. An identical frame at the same origin emits 0 bytes; the
     * %-72s padding still overwrites residue on emitted rows. */
    {
        static char rows[4][80];
        static tui_diff_t diff;
        int r;

        sysmon_bar(cpu, BAR_W, bar);
        snprintf(rows[0], sizeof rows[0], "CPU  [%s] %3d%%", bar, cpu);
        sysmon_bar(sched, BAR_W, bar);
        snprintf(rows[1], sizeof rows[1], "SCHED[%s] %3lu/s", bar, sw);
        sysmon_bar(mem, BAR_W, bar);
        snprintf(rows[2], sizeof rows[2], "MEM  [%s] %d/%d banks (%d KiB free)",
            bar, b->banks_total - b->banks_free, b->banks_total, (int)b->banks_free * 64);
        snprintf(rows[3], sizeof rows[3], "PROCS %d   UPTIME %s   (any key exits)", nproc, up);

        tui_diff_begin(&diff, row, col);
        for (r = 0; r < 4; ++r) {
            if (!tui_diff_take(&diff, r, rows[r]))
                continue;
            printf("\033[%d;%dH", row + r + 1, col + 1);
            printf("%-72s", rows[r]);
        }
        (void)tui_diff_end(&diff, 4);
    }
    fflush(stdout);
}

/* Interactive mode ends on SIGINT (^C): maux_poll reports it as EINTR after
 * running the handler, and the loop below exits cleanly. */
static volatile sig_atomic_t stop = 0;

static void on_sigint(int sig)
{
    (void)sig;
    stop = 1;
}

/* Pace until an absolute tick deadline with an empty mask (pure sleep:
 * maux_poll with mask 0 never reports readiness, only the deadline or a
 * signal ends the wait). Returns 0 to continue, 1 to stop. */
static int pace(unsigned long dl)
{
    int r = maux_poll(0, dl);
    if (r == 0)
        return 0;               /* deadline passed: render next frame */
    if (r < 0 && errno == ENOSYS)
        return 0;               /* no SYS_POLL support: render without sleeping */
    return 1;                   /* EINTR (stop is set) or any other error: stop */
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: sysmon [-n frames]\n");
        return 0;
    }
    struct maux_kstat_sys prev, cur;
    struct maux_tickinfo ti;
    unsigned long elapsed = 0;
    long frames = -1;
    int have_tick, n, row, col;

    if (argc == 3 && strcmp(argv[1], "-n") == 0) {
        frames = atol(argv[2]);
        if (frames < 0)
            frames = 0;
    } else if (argc != 1) {
        fprintf(stderr, "usage: sysmon [-n frames]\n");
        return 2;
    }
    if (maux_kstat_sys(&prev) != 0) {
        printf("SYSMON status=NOKSTAT\n");
        return 0;
    }
    have_tick = maux_tick(&ti) == 0;
    printf("\033[2J\033[H");
    fflush(stdout);
    if (frames >= 0) {
        /* Deterministic mode: exactly N frames, paced sleeps between them.
         * Never reads stdin (console polling always fails EINVAL). */
        for (n = 0; n < frames; n++) {
            if (n > 0 && have_tick) {
                if (maux_tick(&ti) != 0)
                    break;
                if (pace(ti.ticks + SAMPLE_TICKS))
                    break;
            }
            if (maux_kstat_sys(&cur) != 0)
                break;
            elapsed += SAMPLE_TICKS / 60UL;
            sysmon_shift(elapsed, 4, SYSMON_WIDTH, &row, &col);
            render(&prev, &cur, nprocs(), row, col);
            prev = cur;
        }
    } else {
        /* Interactive mode: render until SIGINT (^C). */
        signal(SIGINT, on_sigint);
        for (;;) {
            unsigned long dl;
            if (stop)
                break;
            if (maux_kstat_sys(&cur) != 0)
                break;
            elapsed += SAMPLE_TICKS / 60UL;
            sysmon_shift(elapsed, 4, SYSMON_WIDTH, &row, &col);
            render(&prev, &cur, nprocs(), row, col);
            prev = cur;
            if (maux_tick(&ti) == 0)
                dl = ti.ticks + SAMPLE_TICKS;
            else
                dl = 0;         /* no timer: sleep until a signal */
            if (pace(dl))
                break;
        }
    }
    printf("\n");
    fflush(stdout);
    return 0;
}

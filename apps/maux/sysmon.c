/* sysmon: text-mode system utilization screensaver (M6 workstation).
 *
 * Renders an 80-column live dashboard from SYS_KSTAT (patch 0008): CPU busy
 * bar, scheduler switches bar, RamWorks bank bar, process count, uptime.
 * The dashboard's top-left corner drifts every 10 s inside the 80x24 screen
 * (CRT burn-in protection). Any keypress exits 0 and restores the cursor;
 * -n <frames> renders N frames (for deterministic MAME runs) and exits 0.
 * Without SYS_KSTAT the tool prints status=NOKSTAT and exits 0 (fail-soft:
 * dashboards must never break a login session).
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kstat.h>
#include <maux.h>
#include <unistd.h>

#include "sysmon_common.h"

#define BAR_W 40
#define SCHED_FULL 120          /* switches/sec that fills the sched bar */
#define SAMPLE_TICKS 60         /* ~1 s sampling window at 60 Hz */

static int nprocs(void)
{
    struct maux_kstat_proc p;
    unsigned char slot;
    int n = 0;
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
    char bar[BAR_W + 1], up[16], line[80];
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

    printf("\033[%d;%dH", row + 1, col + 1);
    sysmon_bar(cpu, BAR_W, bar);
    snprintf(line, sizeof line, "CPU  [%s] %3d%%", bar, cpu);
    printf("%-72s\n", line);

    printf("\033[%d;%dH", row + 2, col + 1);
    sysmon_bar(sched, BAR_W, bar);
    snprintf(line, sizeof line, "SCHED[%s] %3lu/s", bar, sw);
    printf("%-72s\n", line);

    printf("\033[%d;%dH", row + 3, col + 1);
    sysmon_bar(mem, BAR_W, bar);
    snprintf(line, sizeof line, "MEM  [%s] %d/%d banks (%d KiB free)",
        bar, b->banks_total - b->banks_free, b->banks_total, (int)b->banks_free * 64);
    printf("%-72s\n", line);

    printf("\033[%d;%dH", row + 4, col + 1);
    snprintf(line, sizeof line, "PROCS %d   UPTIME %s   (any key exits)", nproc, up);
    printf("%-72s\n", line);
    fflush(stdout);
}

int main(int argc, char *argv[])
{
    struct maux_kstat_sys prev, cur;
    struct maux_tickinfo ti;
    unsigned long elapsed = 0;
    long frames = -1;
    int n, row, col;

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
    printf("\033[2J\033[?25l");
    fflush(stdout);
    n = 0;
    for (;;) {
        int r;
        unsigned long dl;
        if (maux_tick(&ti) == 0)
            dl = ti.ticks + SAMPLE_TICKS;
        else
            dl = 0;             /* no ticker: wait for a key only */
        r = maux_poll(MAUX_POLL_FD(0), dl);
        if (r < 0 && errno != EINTR) {
            /* No poll support (stock kernel): block for a key instead. */
            int c = getchar();
            (void)c;
            break;
        }
        if (r > 0) {
            int c = getchar();  /* consume the keystroke */
            (void)c;
            break;
        }
        if (frames >= 0 && n >= frames)
            break;
        if (maux_kstat_sys(&cur) != 0)
            break;
        elapsed += SAMPLE_TICKS / 60UL;
        sysmon_shift(elapsed, 4, SYSMON_WIDTH, &row, &col);
        render(&prev, &cur, nprocs(), row, col);
        prev = cur;
        ++n;
    }
    printf("\033[?25h\n");
    fflush(stdout);
    return 0;
}

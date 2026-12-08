/* iotop -- live and batch I/O / kernel activity monitor (A2-631).
 *
 *   iotop [-d secs] [-n count] [-b]
 *
 * Samples SYS_KSTAT op 0 on a fixed interval and reports per-second deltas:
 * ProDOS MLI reads/writes, pipe reads/writes, syscalls, context switches, the
 * CPU split, and the RamWorks bank pool. Interactive mode refreshes a fixed
 * screen with ANSI/VT100 (the same CSI set sysmon(1) uses, since the maux
 * console supports only ESC[2J ESC[H and ESC[r;cH); `-b` prints plain lines
 * for redirection. `-n count` stops after count samples; interactive mode also
 * ends on ^C (maux_poll reports it as EINTR).
 *
 * Console stdin cannot be polled in maux (maux_poll on fd 0 fails EINVAL, as
 * sysmon.c documents), so a `q` key is honoured only when a non-blocking read
 * happens to succeed; ^C and -n are the reliable exits.
 *
 * 0 kernel bytes: SYS_KSTAT op 0 already exists (kernel patch 0008).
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

/* One rendered sample: the formatter lives in obs_core.h so the host test
 * asserts the exact text the target prints. */
static void obs_sample_row(char *buf, unsigned cap, const obs_snap *a, const obs_snap *b, int first)
{
    obs_iotop_row(buf, cap, a, b, first);
}

int main(int argc, char *argv[])
{
    unsigned long secs = 1;
    uint32_t count = 0, iter = 0;
    int batch = 0, have_prev = 0;
    obs_snap prev, cur;
    int i;
    char row[640];

    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "-b") == 0) {
            batch = 1;
        } else if (strcmp(a, "-d") == 0 && i + 1 < argc) {
            uint32_t v;
            if (obs_parse_pos(argv[++i], &v) != 0) {
                fprintf(stderr, "iotop: -d needs a positive whole number of seconds\n");
                return 2;
            }
            secs = v;
        } else if (strcmp(a, "-n") == 0 && i + 1 < argc) {
            if (obs_parse_pos(argv[++i], &count) != 0) {
                fprintf(stderr, "iotop: -n needs a positive sample count\n");
                return 2;
            }
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            fprintf(stderr, "usage: iotop [-d secs] [-n count] [-b]\n");
            return 0;
        } else {
            fprintf(stderr, "iotop: unknown argument %s\n"
                            "usage: iotop [-d secs] [-n count] [-b]\n", a);
            return 2;
        }
    }

    if (obs_snapshot(&prev) < 0) {
        fprintf(stderr, "iotop: SYS_KSTAT unavailable (%s); no counters to show\n",
                strerror(errno));
        return 1;
    }
    if (!batch)
        printf("\033[2J\033[H");

    for (;;) {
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
        if (iter > 0 && obs_snapshot(&cur) < 0) {
            fprintf(stderr, "iotop: SYS_KSTAT went away (%s)\n", strerror(errno));
            return 1;
        }
        obs_sample_row(row, sizeof row, &prev, &cur, iter == 0 ? 1 : 0);
        if (batch || iter == 0) {
            fputs(row, stdout);
        } else {
            fputs(ROW_HOME, stdout);
            fputs(row, stdout);
        }
        fflush(stdout);

        prev = cur;
        have_prev = 1;
        if (++iter == count)
            return 0;
        if (count == 0 && iter > 0 && !batch) {
            /* best-effort `q`: console polling always fails, but a reader may
             * still deliver a byte. Never blocks (the fd is non-blocking when
             * the console supports it); ignore everything else. */
            char c;
            if (read(0, &c, 1) == 1 && (c == 'q' || c == 'Q'))
                return 0;
        }
    }
    (void)have_prev;
}

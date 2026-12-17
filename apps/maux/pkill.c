/* pkill -- signal processes by name (A2-1070).
 *
 *   pkill [-x] [-f] [-<sig>] pattern
 *
 *   -x       the whole name must equal the pattern (substring otherwise)
 *   -f       match the whole command line, not just the first token
 *   -<sig>   SIGTERM (15) by default; a name (TERM, KILL, ...) or 0..15
 *
 * The process table is SYS_PSTAT, the same one ps uses (see pgrep.c).
 * pkill itself is skipped; a signal that the kernel refuses is reported
 * and does not count. Exit: 0 some process was signalled, 1 none, 2 usage
 * or no process table.
 */

#include "cli_help.h"
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <kstat.h>
#include <tinyfmt.h>

#include "pgrep_core.h"

static void usage(void)
{
    tf_puts(2, "usage: pkill [-x] [-f] [-<sig>] pattern\n");
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    static char cmd[96], name[PG_NAME_MAX];
    const char *pat = 0;
    struct maux_pstat probe;
    int xflag = 0, fflag = 0, sig = SIGTERM;
    int i, hits = 0;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (a[0] == '-' && a[1]) {
            int s = pg_sig(a + 1);

            if (s >= 0) {
                sig = s;
                continue;
            }
            for (const char *p = a + 1; *p; p++) {
                if (*p == 'x')
                    xflag = 1;
                else if (*p == 'f')
                    fflag = 1;
                else {
                    usage();
                    return 2;
                }
            }
        } else if (!pat) {
            pat = a;
        } else {
            usage();
            return 2;
        }
    }
    if (!pat) {
        usage();
        return 2;
    }
    if (maux_pstat(0, &probe) < 0) {
        tf_puts(2, "pkill: process table unavailable\n");
        return 2;
    }
    for (i = 0; i < MAUX_PCB_MAX; i++) {
        struct maux_pstat st;

        if (maux_pstat((unsigned char)i, &st) < 0 || st.state == MAUX_PCB_UNUSED)
            continue;
        if ((int)st.pid == getpid())
            continue;
        if (maux_pstat_cmd((unsigned char)i, cmd, sizeof cmd) < 0)
            continue;
        pg_name(cmd, name, sizeof name);
        if (pg_match(fflag ? cmd : name, pat, xflag)) {
            if (kill(st.pid, sig) == 0) {
                hits++;
            } else {
                tf_puts(2, "pkill: cannot signal pid ");
                tf_u32(2, st.pid);
                tf_nl(2);
            }
        }
    }
    return hits ? 0 : 1;
}

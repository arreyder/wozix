/* pgrep -- find processes by name (A2-1070).
 *
 *   pgrep [-x] [-f] [-l] pattern
 *
 *   -x   the whole name must equal the pattern (substring otherwise)
 *   -f   match the whole command line, not just the first token
 *   -l   print the name (or the command line with -f) after the pid
 *
 * The process table is SYS_PSTAT (maux_pstat/maux_pstat_cmd): the command
 * string is the validated $0200 argv block, or (basename) of the spawn
 * pathname, or "?" -- all in maux text, decoded here. pgrep itself and
 * unused slots are skipped. Exit: 0 some matched, 1 none, 2 usage or no
 * process table. 0 kernel bytes: SYS_PSTAT is the existing ps interface.
 */

#include "cli_help.h"
#include <string.h>
#include <unistd.h>

#include <kstat.h>
#include <tinyfmt.h>

#include "pgrep_core.h"

static void usage(void)
{
    tf_puts(2, "usage: pgrep [-x] [-f] [-l] pattern\n");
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
    int xflag = 0, fflag = 0, lflag = 0;
    int i, hits = 0;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (a[0] == '-' && a[1]) {
            const char *p = a + 1;

            while (*p) {
                if (*p == 'x')
                    xflag = 1;
                else if (*p == 'f')
                    fflag = 1;
                else if (*p == 'l')
                    lflag = 1;
                else {
                    usage();
                    return 2;
                }
                p++;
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
        tf_puts(2, "pgrep: process table unavailable\n");
        return 2;
    }
    /* A2-1792: in name mode a match implies the pattern occurs in cmd
     * (the name is a substring of it), so strstr(cmd, pat) gates the
     * pg_name extraction + match; in -f mode the name is extracted
     * only when -l prints it.  Hit lines are buffered and written in
     * blocks instead of four tf_ calls (four writes) per hit. */
    {
        static char obuf[512];
        unsigned olen = 0;

        for (i = 0; i < MAUX_PCB_MAX; i++) {
            struct maux_pstat st;
            const char *what;
            unsigned v, dn, tn;
            char dig[4];

            if (maux_pstat((unsigned char)i, &st) < 0 || st.state == MAUX_PCB_UNUSED)
                continue;
            if ((int)st.pid == getpid())
                continue;
            if (maux_pstat_cmd((unsigned char)i, cmd, sizeof cmd) < 0)
                continue;
            if (fflag) {
                if (!pg_match(cmd, pat, xflag))
                    continue;
                what = cmd;
            } else {
                if (!strstr(cmd, pat))
                    continue;
                pg_name(cmd, name, sizeof name);
                if (!pg_match(name, pat, xflag))
                    continue;
                what = name;
            }
            if (olen > sizeof obuf - 128) {
                (void)!write(1, obuf, olen);
                olen = 0;
            }
            v = st.pid;
            dn = 0;
            do {
                dig[dn++] = (char)('0' + (int)(v % 10u));
                v /= 10u;
            } while (v);
            while (dn)
                obuf[olen++] = dig[--dn];
            if (lflag) {
                obuf[olen++] = ' ';
                tn = (unsigned)strlen(what);
                memcpy(obuf + olen, what, tn);
                olen += tn;
            }
            obuf[olen++] = '\n';
            ++hits;
        }
        if (olen)
            (void)!write(1, obuf, olen);
    }
    return hits ? 0 : 1;
}

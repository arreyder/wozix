/* ups -- enhanced process status using SYS_KSTAT (patch 0008) + SYS_PSTAT
 *   ups [-a | -e] [-l]
 * Installed alongside stock /bin/ps. Reports PID, PPID, STAT, BANK, BRK(KiB),
 * open FDs, measured CPU TIME (mm:ss.t), %CPU, optional WCHAN (-l), and CMD.
 * Falls back cleanly to SYS_PSTAT on kernels without patch 0008. */

#include "cli_help.h"
#include <kstat.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char state_ch(unsigned char s)
{
    switch (s) {
    case MAUX_PCB_RUNNING:  return 'R';
    case MAUX_PCB_RUNNABLE: return 'r';
    case MAUX_PCB_BLOCKED:  return 'S';
    case MAUX_PCB_ZOMBIE:   return 'Z';
    case MAUX_PCB_STOPPED:  return 'T';
    default:                return '?';
    }
}

static void fmt_time(unsigned long ticks, char *buf)
{
    unsigned long ds = (ticks * 10UL) / 60UL;
    unsigned long sec = ds / 10UL;
    unsigned tenths = (unsigned)(ds % 10UL);
    unsigned long mins = sec / 60UL;
    unsigned s = (unsigned)(sec % 60UL);
    sprintf(buf, "%2lu:%02u.%u", mins, s, tenths);
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: ups [-a|-e] [-l]\n");
        return 0;
    }
    struct maux_kstat_sys ks;
    struct maux_kstat_proc kp;
    struct maux_pstat ps;
    int all = 0, longfmt = 0, c, have_kstat;
    unsigned long tot_ticks = 0;
    unsigned char slot;
    char cmd[48], tbuf[16];

    while ((c = getopt(argc, argv, "aefl")) != -1) {
        switch (c) {
        case 'a': case 'e': all = 1; break;
        case 'f': case 'l': longfmt = 1; break;
        default:
            fprintf(stderr, "usage: ups [-a|-e] [-l]\n");
            return 1;
        }
    }

    have_kstat = (maux_kstat_sys(&ks) == 0);
    if (have_kstat)
        tot_ticks = ks.ticks;

    if (longfmt)
        printf("%3s %3s %2s %3s %4s %2s %4s %7s %4s %s\n",
               "PID", "PPID", "ST", "BNK", "BRK", "FD", "WCH", "TIME", "%CPU", "COMMAND");
    else
        printf("%3s %3s %2s %3s %4s %2s %7s %4s %s\n",
               "PID", "PPID", "ST", "BNK", "BRK", "FD", "TIME", "%CPU", "COMMAND");

    for (slot = 0; slot < MAUX_PCB_MAX; ++slot) {
        unsigned char pid, state, bank, parent, wchan, brk_pg = 0, fds = 0;
        unsigned long pticks = 0;
        unsigned pct = 0;
        char brkbuf[8];

        if (have_kstat) {
            if (maux_kstat_proc(slot, &kp) < 0 || kp.state == MAUX_PCB_UNUSED)
                continue;
            pid = kp.pid; state = kp.state; bank = kp.bank;
            parent = kp.parent; wchan = kp.wchan;
            brk_pg = kp.brk_pages; fds = kp.open_fds;
            pticks = kp.cpu_ticks;
        } else {
            if (maux_pstat(slot, &ps) < 0 || ps.state == MAUX_PCB_UNUSED)
                continue;
            pid = ps.pid; state = ps.state; bank = ps.bank;
            parent = ps.parent; wchan = ps.wchan;
        }

        if (!all && parent == 0 && pid != 1)
            continue;

        maux_pstat_cmd(slot, cmd, sizeof cmd);
        if (brk_pg > 8)
            sprintf(brkbuf, "%uK", (unsigned)((brk_pg - 8 + 3) / 4));
        else
            strcpy(brkbuf, "-");

        if (have_kstat) {
            fmt_time(pticks, tbuf);
            if (tot_ticks > 0)
                pct = (unsigned)((pticks * 100UL) / tot_ticks);
        } else {
            strcpy(tbuf, "   -   ");
        }

        if (longfmt)
            printf("%3u %3u  %c %3u %4s %2u  $%02X %7s %3u%% %s\n",
                   (unsigned)pid, (unsigned)parent, state_ch(state),
                   (unsigned)bank, brkbuf, (unsigned)fds, (unsigned)wchan,
                   tbuf, pct, cmd);
        else
            printf("%3u %3u  %c %3u %4s %2u %7s %3u%% %s\n",
                   (unsigned)pid, (unsigned)parent, state_ch(state),
                   (unsigned)bank, brkbuf, (unsigned)fds, tbuf, pct, cmd);
    }
    return 0;
}

/* motd: M6 workstation message-of-the-day.
 *
 * Prints /etc/motd verbatim (up to 2048 bytes) when present; otherwise a
 * built-in live summary (OS line, RamWorks banks via SYS_KSTAT, uptime,
 * command hint). Always exits 0: a missing file or a stock kernel only
 * changes which lines print, never the exit status.
 */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

#include <kstat.h>

#include "sysmon_common.h"

#define MOTD_PATH "/etc/motd"
#define MOTD_MAX 2048

static void live_summary(void)
{
    struct maux_kstat_sys ks;
    struct maux_tickinfo ti;
    char msg[512];
    int have_mem = 0, have_up = 0;
    unsigned long upticks = 0;

    if (maux_kstat_sys(&ks) == 0 && ks.ticks > 0) {
        have_mem = 1;
        have_up = 1;
        upticks = ks.ticks;
    } else if (maux_tick(&ti) == 0) {
        have_up = 1;
        upticks = ti.ticks;
    }
    motd_summary(msg, sizeof msg,
        have_mem ? "Wozix workstation (patched kernel)" : "Wozix workstation",
        have_mem ? ks.banks_total : 0,
        have_mem ? ks.banks_free : 0, have_mem, upticks, have_up);
    fputs(msg, stdout);
}

int main(void)
{
    static char filebuf[MOTD_MAX + 1];
    int fd = open(MOTD_PATH, O_RDONLY);

    if (fd >= 0) {
        int n = (int)read(fd, filebuf, MOTD_MAX);
        unsigned i;

        close(fd);
        if (n < 0)
            n = 0;
        /* maux text arrives high-bit set with CR ends; the console wants
         * plain LF text (A2-1744: raw read has no stdio text mode). */
        for (i = 0; i < (unsigned)n; ++i) {
            char c = (char)(filebuf[i] & 0x7f);

            filebuf[i] = (c == '\r') ? '\n' : c;
        }
        filebuf[n] = '\0';
        fputs(filebuf, stdout);
        return 0;
    }
    live_summary();
    return 0;
}

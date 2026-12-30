/* crond -- userland cron daemon (A2-665).
 *
 *   crond                     run forever: @reboot once, then one pass per
 *                             wall-clock minute from /etc/crontab
 *
 * Reads /etc/crontab every minute (edits take effect without a restart),
 * matches entries with cron_core.h (Vixie semantics), and runs due commands
 * by spawning them directly (maux_spawn, never fork/execve) and reaping each
 * child before the next minute starts (sequential: a long job delays later
 * minutes, which run-when-due then catches up). Each start/finish is logged
 * through /bin/logger when present. No shell: the command line is split on
 * blanks, argv[0] must be an absolute maux path, and there are no redirects,
 * pipes, or backgrounding. Stops on SIGTERM/SIGINT (default dispositions).
 *
 * Enablement is the service manager's job (`service crond enable`, which
 * writes ENABLE_CROND=YES): crond itself just runs.
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tz.h"
#include <unistd.h>

#include "cron_core.h"
#include "rc_conf.h"

#define CRON_PATH      "/etc/crontab"
#define CRON_MAX_JOBS  8        /* spawns reaped per minute before moving on */
#define CRON_ARGV_MAX  16

static struct cron_entry cron_tab[CRON_MAX_ENTRIES];
static char cron_file[4096];

static void cron_log(const char *msg1, const char *msg2)
{
    char *av[8];
    int ac = 0;

    if (access("/bin/logger", X_OK) != 0)
        return;
    av[ac++] = (char *)"/bin/logger";
    av[ac++] = (char *)"logger";
    av[ac++] = (char *)"-t";
    av[ac++] = (char *)"crond";
    av[ac++] = (char *)msg1;
    if (msg2)
        av[ac++] = (char *)msg2;
    av[ac] = 0;
    {
        pid_t p = maux_spawn(av[0], av, 0, maux_environ);
        unsigned char st;
        if (p >= 0)
            (void)maux_wait(&st);
    }
}

/* Split a command line on blanks (no shell, no quotes). Returns argc, or -1
 * when there is nothing to run or the argv array is too small. */
static int cron_split(char *cmd, char *av[], int maxa)
{
    int ac = 0;

    for (;;) {
        while (*cmd == ' ' || *cmd == '\t')
            cmd++;
        if (!*cmd)
            break;
        if (ac + 1 >= maxa)
            return -1;
        av[ac++] = cmd;
        while (*cmd && *cmd != ' ' && *cmd != '\t')
            cmd++;
        if (*cmd)
            *cmd++ = '\0';
    }
    av[ac] = 0;
    return ac;
}

/* Load and validate /etc/crontab into cron_tab. Bad lines are logged and
 * skipped (crontab(1) validates on install, so a live file should be
 * clean); a missing file is an empty table, not an error. Returns the
 * entry count, or -1 on I/O failure. */
static int cron_load(void)
{
    int fd = open(CRON_PATH, O_RDONLY), n, count = 0, lineno = 0;
    const char *p, *end;

    if (fd < 0)
        return 0;
    n = read(fd, cron_file, sizeof cron_file - 1);
    if (n == (int)sizeof cron_file - 1) {
        /* A cut line could parse as a different valid entry, so a table
         * that does not provably end here is ignored, not half-run. */
        char extra;
        if (read(fd, &extra, 1) != 0) {
            close(fd);
            cron_log("/etc/crontab too long, ignored", 0);
            return 0;
        }
    }
    close(fd);
    if (n <= 0)
        return n < 0 ? -1 : 0;
    cron_file[n] = '\0';
    p = cron_file;
    end = cron_file + n;
    while (p < end && count < CRON_MAX_ENTRIES) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        char line[CRON_LINE_MAX + 1];
        const char *s;
        lineno++;
        if (len > CRON_LINE_MAX) {
            char msg[64];
            snprintf(msg, sizeof msg, "line %d too long, skipped", lineno);
            cron_log(msg, 0);
            p = nl ? nl + 1 : end;
            continue;
        }
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? nl + 1 : end;
        s = line;
        while (*s == ' ' || *s == '\t')
            s++;
        if (!*s || *s == '#')
            continue;
        if (cron_parse_line(line, &cron_tab[count]) < 0) {
            char msg[64];
            snprintf(msg, sizeof msg, "line %d invalid, skipped", lineno);
            cron_log(msg, 0);
            continue;
        }
        count++;
    }
    return count;
}

/* Run one command synchronously and log the outcome. */
static void cron_run(const char *cmd)
{
    static char buf[CRON_CMD_MAX + 32];
    char *av[CRON_ARGV_MAX];
    pid_t p;
    unsigned char st = 0;
    unsigned n = 0;

    while (cmd[n] && n + 1 < sizeof buf) {
        buf[n] = cmd[n];
        n++;
    }
    buf[n] = '\0';
    if (cron_split(buf, av, CRON_ARGV_MAX) <= 0 || av[0][0] != '/') {
        cron_log("cannot run (needs an absolute path):", cmd);
        return;
    }
    p = maux_spawn(av[0], av, 0, maux_environ);
    if (p < 0) {
        cron_log("spawn failed:", cmd);
        return;
    }
    (void)maux_wait(&st);
    {
        char msg[96];
        snprintf(msg, sizeof msg, "ran %s status %u", cmd, (unsigned)st);
        cron_log(msg, 0);
    }
}

int main(int argc, char *argv[])
{
    char pp[RC_PIDPATH_MAX];
    struct timespec ts;
    long last_min = -1;
    int i, count;

    (void)argc;
    (void)argv;
    if (rc_pid_path("crond", pp, sizeof pp) == 0) {
        int fd = open(pp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            char nbuf[24];
            int n = snprintf(nbuf, sizeof nbuf, "%d\n", (int)getpid());
            if (n > 0)
                (void)write(fd, nbuf, (unsigned)n);
            close(fd);
        }
    }
    cron_log("crond started", 0);

    /* @reboot entries run once, before the first minute boundary. */
    count = cron_load();
    if (count > 0) {
        for (i = 0; i < count; i++)
            if (cron_tab[i].reboot)
                cron_run(cron_tab[i].cmd);
    }

    for (;;) {
        int minute, hour, dom, mon, dow;
        long cur_min;
        struct maux_tickinfo tick;
        struct maux_tz tz;
        unsigned long mono;

        if (clock_gettime(CLOCK_REALTIME, &ts) < 0) {
            /* No wall clock (no clock card): wait a minute and retry. */
            if (maux_tick(&tick) == 0)
                (void)maux_poll(0, tick.ticks + 3600UL);
            continue;
        }
        /* A2-1637: match the LOCAL wall clock (the RTC and time() are UTC).
         * Loaded every minute so `tzset` takes effect without a restart;
         * the sleep below stays a duration, so a DST jump cannot park us. */
        maux_tz_load(&tz, 0, 0);
        cron_wall((long)ts.tv_sec + maux_tz_offset(&tz, (long)ts.tv_sec),
                  &minute, &hour, &dom, &mon, &dow);
        cur_min = (long)ts.tv_sec / 60L;
        if (cur_min != last_min) {
            int ran = 0;
            last_min = cur_min;
            count = cron_load();
            for (i = 0; i < count && ran < CRON_MAX_JOBS; i++) {
                if (!cron_tab[i].reboot &&
                    cron_due(&cron_tab[i], minute, hour, dom, mon, dow)) {
                    cron_run(cron_tab[i].cmd);
                    ran++;
                }
            }
            if (ran >= CRON_MAX_JOBS && i < count)
                cron_log("minute overfull, some jobs skipped", 0);
        }
        /* Sleep until the next wall-clock minute boundary, in ticks.
         * The wait is a duration (never an epoch), so a clock step cannot
         * park the daemon, and it is capped so a wild clock still wakes. */
        if (maux_tick(&tick) != 0)
            continue;
        mono = tick.ticks;
        {
            long wait_s = (cur_min + 1) * 60L - (long)ts.tv_sec;
            if (wait_s < 1)
                wait_s = 1;
            if (wait_s > 300)
                wait_s = 300;
            (void)maux_poll(0, mono + (unsigned long)wait_s * 60UL);
        }
    }
    return 0;
}

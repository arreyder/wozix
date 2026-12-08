/* service -- minimal BSD-style service manager for maux (M6 item #6).
 *
 *   service [-f /etc/rc.conf] <name> start|stop|restart|status
 *   service [-f /etc/rc.conf] list
 *   service [-f /etc/rc.conf] boot     (single-pass: start enabled services)
 *
 * Strictly POSIX/maux syscalls (open/read/write/unlink/fork/execv/kill/
 * waitpid/stat/access) -- zero direct ProDOS MLI calls (M7+ Minix v2
 * portability rule). PID files live under SVC_RUN_DIR (/tmp, ProDOS-legal and
 * auto-cleared on cold boot; trivially switchable to /var/run under M7+).
 *
 * A daemon already running (PID file + kill(pid,0) == 0) is a no-op start;
 * a stale PID file is unlinked. `stop` sends SIGTERM and paces with
 * maux_poll(0, clock()+10) -- NEVER the console fd 0 (un-pollable on maux).
 * `status` exits 0 (running) or 3 (stopped), the LSB/BSD convention.
 */
#include <errno.h>
#include <fcntl.h>
#include <maux.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "rc_conf.h"

#define SVC_LOGGER "/bin/logger"

/* Boot order (single pass in `boot`). */
static const char *const service_names[] = { "vidmode", "dmesg", "timesync", "inetd" };
#define NSERVICES ((int)(sizeof service_names / sizeof service_names[0]))

static void usage(void)
{
    fprintf(stderr,
            "usage: service [-f /etc/rc.conf] <name> start|stop|restart|status\n"
            "       service [-f /etc/rc.conf] list\n"
            "       service [-f /etc/rc.conf] boot\n");
}

static int read_conf_file(const char *path, struct rc_conf *c)
{
    FILE *f = fopen(path, "r");
    char buf[1024];
    size_t n;

    if (!f)
        return -1;
    n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return rc_conf_parse(buf, c);
}

static int read_pid_file(const char *path, int *pid)
{
    FILE *f = fopen(path, "r");
    char buf[32];

    if (!f)
        return -1;
    if (!fgets(buf, sizeof buf, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return rc_parse_pid(buf, pid);
}

static int write_pid_file(const char *path, int pid)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fprintf(f, "%d\n", pid);
    return fclose(f) == 0 ? 0 : -1;
}

static int proc_alive(int pid)
{
    return kill(pid, 0) == 0;
}

/* Best-effort start/stop event via /bin/logger; non-fatal if absent. */
static void svc_log(const struct rc_conf *c, const char *name, const char *ev)
{
    pid_t p;

    if (access(SVC_LOGGER, X_OK) != 0)
        return;
    p = fork();
    if (p == 0) {
        char msg[64];
        snprintf(msg, sizeof msg, "service %s %s", name, ev);
        if (c->syslog_host[0])
            execl(SVC_LOGGER, "logger", "-t", "service", "-H", c->syslog_host, msg, (char *)0);
        else
            execl(SVC_LOGGER, "logger", "-t", "service", msg, (char *)0);
        _exit(127);
    } else if (p > 0) {
        waitpid(p, 0, 0);
    }
}

static int spawn(const struct rc_service *s, const struct rc_conf *c, pid_t *out)
{
    pid_t p = fork();

    if (p < 0)
        return -1;
    if (p == 0) {
        if (strcmp(s->name, "vidmode") == 0)
            execl(s->path, "vidmode", c->vidmode, (char *)0);
        else if (strcmp(s->name, "timesync") == 0)
            execl(s->path, "timesync",
                  c->timesync_host[0] ? c->timesync_host : "127.0.0.1:37", (char *)0);
        else
            execl(s->path, s->name, (char *)0);
        _exit(127);
    }
    if (out)
        *out = p;
    return 0;
}

static int do_start(const struct rc_service *s, const struct rc_conf *c, int quiet)
{
    char pp[RC_PIDPATH_MAX];
    int pid = 0;

    if (!s)
        return 1;
    if (s->daemon) {
        if (rc_pid_path(s->name, pp, sizeof pp) != 0)
            return 1;
        if (read_pid_file(pp, &pid) == 0 && proc_alive(pid)) {
            if (!quiet)
                printf("%s: already running (pid %d)\n", s->name, pid);
            return 0;
        }
        unlink(pp);                     /* stale or absent */
        {
            pid_t p;
            if (spawn(s, c, &p) < 0) {
                fprintf(stderr, "service: fork failed\n");
                return 1;
            }
            write_pid_file(pp, (int)p);
            if (!quiet)
                printf("%s: started (pid %d)\n", s->name, (int)p);
        }
        svc_log(c, s->name, "start");
    } else {
        pid_t p;
        int st = 0;
        if (strcmp(s->name, "timesync") == 0 && !c->timesync_host[0]) {
            if (!quiet)
                printf("timesync: no TIMESYNC_HOST configured, skipped\n");
            return 0;
        }
        if (spawn(s, c, &p) < 0) {
            fprintf(stderr, "service: fork failed\n");
            return 1;
        }
        waitpid(p, &st, 0);
        if (!quiet)
            printf("%s: ran\n", s->name);
    }
    return 0;
}

static int do_stop(const struct rc_service *s, const struct rc_conf *c, int quiet)
{
    char pp[RC_PIDPATH_MAX];
    int pid = 0;

    if (!s || !s->daemon)
        return 1;
    if (rc_pid_path(s->name, pp, sizeof pp) != 0)
        return 1;
    if (read_pid_file(pp, &pid) != 0) {
        if (!quiet)
            printf("%s: not running\n", s->name);
        unlink(pp);
        return 0;
    }
    if (proc_alive(pid)) {
        kill(pid, SIGTERM);
        maux_poll(0, (unsigned long)clock() + 10UL);   /* never console fd 0 */
    }
    unlink(pp);
    if (!quiet)
        printf("%s: stopped\n", s->name);
    svc_log(c, s->name, "stop");
    return 0;
}

static int do_status(const struct rc_service *s)
{
    char pp[RC_PIDPATH_MAX];
    int pid = 0;

    if (!s)
        return 3;
    if (!s->daemon) {
        printf("%s: one-shot (no pid)\n", s->name);
        return 3;
    }
    if (rc_pid_path(s->name, pp, sizeof pp) != 0)
        return 3;
    if (read_pid_file(pp, &pid) == 0 && proc_alive(pid)) {
        printf("%s: running (pid %d)\n", s->name, pid);
        return 0;
    }
    printf("%s: stopped\n", s->name);
    return 3;
}

static int svc_enabled(const struct rc_service *s, const struct rc_conf *c)
{
    if (strcmp(s->name, "inetd") == 0)
        return c->enable_inetd;
    if (strcmp(s->name, "dmesg") == 0)
        return c->enable_dmesg;
    if (strcmp(s->name, "timesync") == 0)
        return c->enable_timesync;
    return 1;                           /* vidmode always runs */
}

static int cmd_list(const struct rc_conf *c)
{
    int i;
    for (i = 0; i < NSERVICES; ++i) {
        const struct rc_service *s = rc_service_lookup(service_names[i]);
        char pp[RC_PIDPATH_MAX];
        int pid = 0, running = 0;
        if (s && s->daemon && rc_pid_path(s->name, pp, sizeof pp) == 0 &&
            read_pid_file(pp, &pid) == 0 && proc_alive(pid))
            running = 1;
        printf("%-9s %s %s\n", service_names[i],
               svc_enabled(s, c) ? "enabled" : "disabled",
               running ? "(running)" : "");
    }
    return 0;
}

static int cmd_boot(const struct rc_conf *c)
{
    int i;
    for (i = 0; i < NSERVICES; ++i) {
        const struct rc_service *s = rc_service_lookup(service_names[i]);
        if (s && svc_enabled(s, c))
            (void)do_start(s, c, 1);
    }
    svc_log(c, "boot", "complete");
    return 0;
}

int main(int argc, char *argv[])
{
    const char *conf = "/etc/rc.conf";
    struct rc_conf c;
    int i, argi;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-f") == 0 && i + 1 < argc)
            conf = argv[++i];
        else
            break;
    }
    argi = i;
    if (read_conf_file(conf, &c) != 0) {
        fprintf(stderr, "service: cannot read %s\n", conf);
        return 1;
    }
    if (argi >= argc) {
        usage();
        return 2;
    }
    if (strcmp(argv[argi], "list") == 0)
        return cmd_list(&c);
    if (strcmp(argv[argi], "boot") == 0)
        return cmd_boot(&c);
    {
        const struct rc_service *s;
        const char *action;
        if (argi + 1 >= argc) {
            usage();
            return 2;
        }
        s = rc_service_lookup(argv[argi]);
        if (!s) {
            fprintf(stderr, "service: unknown service '%s'\n", argv[argi]);
            return 2;
        }
        action = argv[argi + 1];
        if (strcmp(action, "start") == 0)
            return do_start(s, &c, 0);
        if (strcmp(action, "stop") == 0)
            return do_stop(s, &c, 0);
        if (strcmp(action, "restart") == 0) {
            (void)do_stop(s, &c, 1);
            return do_start(s, &c, 0);
        }
        if (strcmp(action, "status") == 0)
            return do_status(s);
        fprintf(stderr, "service: unknown action '%s'\n", action);
        return 2;
    }
}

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
#if !defined(__MOS__) && !defined(__llvm_mos__)
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <fcntl.h>
#ifndef SERVICE_HOST
#include <maux.h>
#endif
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
static const char *const service_names[] = { "vidmode", "dmesg", "timesync", "inetd", "crond", "netd" };
#define NSERVICES ((int)(sizeof service_names / sizeof service_names[0]))

static void usage(void)
{
    fprintf(stderr,
            "usage: service [-f /etc/rc.conf] [-p piddir] <name> start|stop|restart|status\n"
            "       service [-f /etc/rc.conf] [-p piddir] <name> enable|disable\n"
            "       service [-f /etc/rc.conf] [-p piddir] list\n"
            "       service [-f /etc/rc.conf] [-p piddir] boot\n");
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
/* ---- process launch (A2-602) ----
 *
 * maux has no exec(): execve spawns a child and waits, so fork+execv can
 * neither background a daemon (the stub is what gets the pid) nor deliver
 * SIGTERM to the real program. Daemons therefore launch with the
 * SYS_SPAWN primitive maux_spawn(), which returns the real pid
 * synchronously and reports spawn errors directly. The host build keeps a
 * fork()+execv() path behind SERVICE_HOST with the exec-status pipe
 * (EOF = launched, one errno byte = exec failed; close-on-exec holds on
 * Linux, and EOF can never arrive early because the daemon inherits no
 * write end). No /bin/sh is spawned on either target.
 */
#ifdef SERVICE_HOST
static int spawn_prog(const char *path, char *const argv[], int detach, pid_t *out)
{
    int pfd[2];
    pid_t c;
    char eb;
    int r;
    (void)detach; /* host daemons inherit stdio (short-lived test use) */
    if (pipe(pfd) < 0)
        return -1;
    if (fcntl(pfd[1], F_SETFD, FD_CLOEXEC) < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    c = fork();
    if (c < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (c == 0) {
        close(pfd[0]);
        execv(path, argv);
        eb = (char)errno;
        /* Best effort: report why exec failed. If even this write
         * fails the parent still sees EOF once we exit below. */
        if (write(pfd[1], &eb, 1) != 1) {
        }
        close(pfd[1]);
        _exit(127);
    }
    close(pfd[1]);
    /* A2-610 F2: retry on EINTR. Any other r < 0 is a launch failure,
     * not a silent success. */
    do {
        r = read(pfd[0], &eb, 1);
    } while (r < 0 && errno == EINTR);
    close(pfd[0]);
    if (r != 0) {
        int st;
        while (waitpid(c, &st, 0) < 0 && errno == EINTR) {
        }
        if (r > 0)
            errno = (int)(unsigned char)eb;   /* exec failed */
        return -1;
    }
    if (out)
        *out = c;
    return 0;
}

static int run_wait(const char *path, char *const argv[])
{
    pid_t c = fork();
    int st;
    if (c < 0)
        return -1;
    if (c == 0) {
        execv(path, argv);
        _exit(127);
    }
    while (waitpid(c, &st, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(st))
        return 1;
    return WEXITSTATUS(st);
}
#else
static int spawn_prog(const char *path, char *const argv[], int detach, pid_t *out)
{
    /* A daemon must not hold the caller's terminal fds open: give it
     * /dev/null for 0/1/2 and close the spare descriptor in the child.
     * One-shots inherit 0-2 (fdact NULL) so dmesg etc. keep working.
     * Failing closed when /dev/null is missing: silently inheriting the
     * terminal would reintroduce exactly what this detaches. */
    int nullfd = -1;
    unsigned char acts[16];
    int ai = 0;
    pid_t p;
    if (detach) {
        nullfd = open("/dev/null", O_RDONLY);
        if (nullfd < 0 || nullfd > 250)
            return -1;
        acts[ai++] = MAUX_FDACT_DUP;
        acts[ai++] = 0;
        acts[ai++] = (unsigned char)nullfd;
        acts[ai++] = MAUX_FDACT_DUP;
        acts[ai++] = 1;
        acts[ai++] = (unsigned char)nullfd;
        acts[ai++] = MAUX_FDACT_DUP;
        acts[ai++] = 2;
        acts[ai++] = (unsigned char)nullfd;
        acts[ai++] = MAUX_FDACT_CLOSE;
        acts[ai++] = (unsigned char)nullfd;
        acts[ai++] = 0;
        acts[ai++] = MAUX_FDACT_END;
    }
    p = maux_spawn(path, argv, detach ? acts : 0, maux_environ);
    if (nullfd >= 0)
        close(nullfd);
    if (p < 0)
        return -1;
    if (out)
        *out = p;
    return 0;
}

static int run_wait(const char *path, char *const argv[])
{
    unsigned char st = 0;
    pid_t p = maux_spawn(path, argv, 0, maux_environ);
    if (p < 0)
        return -1;
    if (maux_wait(&st) < 0)
        return -1;
    return (int)st;
}
#endif

static void svc_log(const struct rc_conf *c, const char *name, const char *ev)
{
    char msg[64];
    char *av[8];
    int ac = 0;

    if (access(SVC_LOGGER, X_OK) != 0)
        return;
    snprintf(msg, sizeof msg, "service %s %s", name, ev);
    av[ac++] = (char *)SVC_LOGGER;
    av[ac++] = (char *)"logger";
    av[ac++] = (char *)"-t";
    av[ac++] = (char *)"service";
    if (c->syslog_host[0]) {
        av[ac++] = (char *)"-H";
        av[ac++] = (char *)c->syslog_host;
    }
    av[ac++] = msg;
    av[ac] = 0;
    (void)run_wait(av[0], av);
}

static int build_argv(const struct rc_service *s, const struct rc_conf *c,
                      char *av[], int maxa)
{
    int ac = 0;
#ifdef SERVICE_TEST_HOOK
    ac = rc_hook_argv(s->name, av, maxa);
#endif
    if (ac != 0)
        return ac;
    if (maxa < 4)
        return 0;
    av[ac++] = (char *)s->path;
    if (strcmp(s->name, "vidmode") == 0) {
        av[ac++] = (char *)"vidmode";
        av[ac++] = (char *)c->vidmode;
    } else if (strcmp(s->name, "timesync") == 0) {
        av[ac++] = (char *)"timesync";
        av[ac++] = c->timesync_host[0] ? (char *)c->timesync_host : (char *)"127.0.0.1:37";
    } else if (strcmp(s->name, "netd") == 0) {
        /* netd parses its own flags, so it must NOT get the service-name
         * marker the other services take as argv[1]; -t enables the tap
         * a2dump reads (A2-687). */
        av[ac++] = (char *)"-t";
    } else {
        av[ac++] = (char *)s->name;
    }
    av[ac] = 0;
    return ac;
}

static int spawn(const struct rc_service *s, const struct rc_conf *c, pid_t *out)
{
    char *av[20];
    if (build_argv(s, c, av, 20) <= 0)
        return -1;
    return spawn_prog(av[0], av, s->daemon, out);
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
                fprintf(stderr, "service: %s: spawn failed\n", s->name);
                return 1;
            }
            write_pid_file(pp, (int)p);
            if (!quiet)
                printf("%s: started (pid %d)\n", s->name, (int)p);
        }
        svc_log(c, s->name, "start");
    } else {
        /* one-shot: run to completion. A spawn failure is an error,
         * not "ran"; a nonzero child status is reported rather than
         * hidden (A2-601 silent-"ran" finding). */
        char *av[20];
        int st;
        if (strcmp(s->name, "timesync") == 0 && !c->timesync_host[0]) {
            if (!quiet)
                printf("timesync: no TIMESYNC_HOST configured, skipped\n");
            return 0;
        }
        if (build_argv(s, c, av, 20) <= 0) {
            fprintf(stderr, "service: %s: bad argv\n", s->name);
            return 1;
        }
        st = run_wait(av[0], av);
        if (st < 0) {
            fprintf(stderr, "service: %s: spawn failed\n", s->name);
            return 1;
        }
        if (st != 0) {
            if (!quiet)
                printf("%s: failed (status %d)\n", s->name, st);
            return 1;
        }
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
#ifdef SERVICE_HOST
        sleep(1); /* paced SIGTERM wait (host; maux uses maux_poll) */
#else
        maux_poll(0, (unsigned long)clock() + 10UL);   /* never console fd 0 */
#endif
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
    if (strcmp(s->name, "crond") == 0)
        return c->enable_crond;
    if (strcmp(s->name, "netd") == 0)
        return c->enable_netd;
    return c->vidmode[0] != '\0';       /* vidmode, unless VIDMODE= */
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

/* Flip ENABLE_<NAME> in the rc.conf file itself (not just the parsed
 * struct), preserving comments, blank lines and other keys. The service
 * must be a registry entry; anything else was already rejected. */
static int cmd_enable(const char *conf, const char *name, int yes)
{
    static char text[2048], out[2048];
    FILE *f = fopen(conf, "r");
    size_t n;
    int rc;
    FILE *o;

    if (!f) {
        fprintf(stderr, "service: cannot read %s\n", conf);
        return 1;
    }
    n = fread(text, 1, sizeof text - 1, f);
    if (n == sizeof text - 1 && fgetc(f) != EOF) {
        fclose(f);
        fprintf(stderr, "service: %s too large to edit\n", conf);
        return 1;
    }
    fclose(f);
    text[n] = '\0';
    rc = rc_conf_set_enable(text, name, yes, out, sizeof out);
    if (rc < 0) {
        fprintf(stderr, "service: cannot set ENABLE_%s\n", name);
        return 1;
    }
    o = fopen(conf, "w");
    if (!o) {
        fprintf(stderr, "service: cannot write %s\n", conf);
        return 1;
    }
    if (fputs(out, o) == EOF) {
        fclose(o);
        fprintf(stderr, "service: cannot write %s\n", conf);
        return 1;
    }
    fclose(o);
    printf("service: %s %s\n", name, yes ? "enabled" : "disabled");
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
        else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            /* A2-611: a private pid-file directory (SVC_RUN_DIR default).
             * The host test uses a mkdtemp dir so concurrent runs cannot
             * race on the real /tmp/<name>.pid. */
            if (rc_set_run_dir(argv[++i]) != 0) {
                fprintf(stderr, "service: bad -p directory\n");
                return 2;
            }
        } else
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
        if (strcmp(action, "enable") == 0)
            return cmd_enable(conf, s->name, 1);
        if (strcmp(action, "disable") == 0)
            return cmd_enable(conf, s->name, 0);
        fprintf(stderr, "service: unknown action '%s'\n", action);
        return 2;
    }
}

/* service -- minimal BSD-style service manager for maux (M6 item #6).
 *
 *   service [-f /etc/rc.conf] <name> start|stop|restart|status
 *   service [-f /etc/rc.conf] list
 *   service [-f /etc/rc.conf] boot     (single-pass: start enabled services)
 *
 * Strictly POSIX/maux syscalls (open/read/write/unlink/spawn/kill/
 * waitpid/stat/access) -- zero direct ProDOS MLI calls (M7+ Minix v2
 * portability rule). PID files live under SVC_RUN_DIR (/tmp, ProDOS-legal and
 * auto-cleared on cold boot; trivially switchable to /var/run under M7+).
 *
 * A daemon already running (PID file + kill(pid,0) == 0) is a no-op start;
 * a stale PID file is unlinked. `stop` sends SIGTERM and paces with
 * maux_poll(0, clock()+10) -- NEVER the console fd 0 (un-pollable on maux).
 * `status` exits 0 (running) or 3 (stopped), the LSB/BSD convention.
 */

/* A2-1569: the feature-test macro must precede every system header; the
 * help header includes <string.h>, so it cannot come first. */
#if !defined(__MOS__) && !defined(__llvm_mos__)
#define _GNU_SOURCE
#endif
#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#ifdef SERVICE_HOST
#include "../../scripts/spawn-host/shim.h"
#else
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

#ifndef SERVICE_HOST
#include <ksock.h>
#include <kstat.h>
#include "ssc_slot.h"
#endif

#define SVC_LOGGER "/bin/logger"

/* A2-1246: P6.14 auto-start rule -- a machine this large has the RAM to
 * run inetd and a chip to give it sockets (the owner's 4 MB RamWorks +
 * Uthernet II). Everything smaller, chipped or not, keeps the rc.conf
 * decision exactly as before. */
#define SVC_INETD_AUTO_BANKS 8

/* The probe's own temporary listener port. A listening socket needs a real
 * port (0 is not one), so the probe takes a high one nothing uses and closes
 * it at once. */
#define SVC_INETD_PROBE_PORT 49153u

#if defined(SERVICE_HOST)
/* Host test hooks: banks and chip presence are inputs, so the decision is
 * unit-tested without a guest (SERVICE_TEST_*, never in the maux build). */
static int svc_boot_banks(void)
{
    const char *v = getenv("SERVICE_TEST_BANKS");
    return v ? atoi(v) : 0;
}

static int svc_boot_chip(void)
{
    const char *v = getenv("SERVICE_TEST_W5100");
    return v && atoi(v) > 0;
}
#else
static int svc_boot_banks(void)
{
    struct maux_kstat_sys st;
    if (maux_kstat_sys(&st) != 0)
        return 0;                       /* stock kernel: no SYS_KSTAT */
    return (int)st.banks_total;
}

/* A socket driver answers a listen; no chip/driver/kernel gives ENODEV,
 * ENOSYS or EINVAL. The ephemeral listener is closed at once, so the
 * probe leaves no chip socket or port behind. */
static int svc_boot_chip(void)
{
    int fd = ksock_listen(SVC_INETD_PROBE_PORT);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
}
#endif

/* Boot order (single pass in `boot`). getty sits after netd: its boot
 * start is suppressed while netd is enabled (P6.17), and ordering the
 * check after netd's own start decision keeps that obvious. */
static const char *const service_names[] = { "vidmode", "dmesg", "timesync", "inetd", "crond", "netd", "getty", "httpd", "gopherd" };
#define NSERVICES ((int)(sizeof service_names / sizeof service_names[0]))

/* Boot-args file (A2-1105): /boot/cmdline is the existing a2boot handoff
 * file; runlevel=/single words there override DEFAULT_RUNLEVEL in
 * userland only -- 0 kernel/boot bytes. `-b <file>` overrides (host). */
static const char *boot_cmdline_path = "/boot/cmdline";

static void usage(void)
{
    fprintf(stderr,
            "usage: service [-f /etc/rc.conf] [-p piddir] [-b cmdline] <name> start|stop|restart|status\n"
            "       service [-f /etc/rc.conf] [-p piddir] [-b cmdline] <name> enable|disable\n"
            "       service [-f /etc/rc.conf] [-p piddir] [-b cmdline] list\n"
            "       service [-f /etc/rc.conf] [-p piddir] [-b cmdline] boot\n"
            "       service [-f /etc/rc.conf] fsck\n"
            "       service [-f /etc/rc.conf] [-p piddir] [-b cmdline] runlevel [<1|2|3>]\n");
}

/* A2-1720: fd I/O, not stdio FILEs.  A2-1637 grew this image and left
 * __heap_default_limit at 190 B, too small for fopen's FILE + buffer, so
 * every read of /etc/rc.conf failed at boot ("service: cannot read") and no
 * service started.  open/read/write allocate nothing; they reach the same
 * rw.c byte path fopen's FILE did, so the text on the card is unchanged. */
static int fd_slurp(const char *path, char *buf, size_t cap)
{
    size_t n = 0;
    int fd = open(path, O_RDONLY);

    if (fd < 0)
        return -1;
    while (n + 1 < cap) {
        int r = read(fd, buf + n, (unsigned)(cap - 1 - n));
        if (r <= 0)
            break;
        n += (size_t)r;
    }
    if (n + 1 >= cap) {                 /* full: is there more? */
        char extra;
        if (read(fd, &extra, 1) > 0)
            n = cap;                    /* caller: too large */
    }
    close(fd);
    if (n < cap)
        buf[n] = '\0';
    return (int)n;
}

static int fd_spill(const char *path, const char *text)
{
    size_t n = strlen(text);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

    if (fd < 0)
        return -1;
    while (n) {
        int w = write(fd, text, (unsigned)n);
        if (w <= 0) {
            close(fd);
            return -1;
        }
        text += w;
        n -= (size_t)w;
    }
    return close(fd) == 0 ? 0 : -1;
}

static int fd_spill_int(const char *path, int v)
{
    char b[16];
    snprintf(b, sizeof b, "%d\n", v);
    return fd_spill(path, b);
}

static int read_conf_file(const char *path, struct rc_conf *c)
{
    char buf[1024];

    if (fd_slurp(path, buf, sizeof buf) < 0)
        return -1;
    buf[sizeof buf - 1] = '\0';           /* as before: the first 1023 B */
    return rc_conf_parse(buf, c);
}

static int read_pid_file(const char *path, int *pid)
{
    char buf[32];
    int n = fd_slurp(path, buf, sizeof buf);

    if (n <= 0)
        return -1;
    buf[sizeof buf - 1] = '\0';
    {                                     /* fgets: the first line only */
        char *nl = strchr(buf, '\n');
        if (nl)
            nl[1] = '\0';
    }
    return rc_parse_pid(buf, pid);
}

static int write_pid_file(const char *path, int pid)
{
    return fd_spill_int(path, pid);
}

static int proc_alive(int pid)
{
    return kill(pid, 0) == 0;
}

/* SYS_SPAWN returns the daemon's own PID for the pidfile and SIGTERM. */
static int spawn_prog(const char *path, char *const argv[], int detach, pid_t *out)
{
    int nullfd = -1;
    unsigned char acts[11];
    pid_t p;
    if (detach) {
        /* Keep terminal references out of the daemon. Failing to open
         * /dev/null is a launch error. */
        nullfd = open("/dev/null", O_RDWR);
        if (nullfd < 0)
            return -1;
        if (nullfd > 255) {
            close(nullfd);
            errno = EBADF;
            return -1;
        }
        acts[0] = MAUX_FDACT_DUP; acts[1] = 0; acts[2] = nullfd;
        acts[3] = MAUX_FDACT_DUP; acts[4] = 1; acts[5] = nullfd;
        acts[6] = MAUX_FDACT_DUP; acts[7] = 2; acts[8] = nullfd;
        acts[9] = MAUX_FDACT_END; acts[10] = 0;
    }
    p = maux_spawn(path, argv, detach ? acts : 0, maux_environ);
    if (nullfd >= 0) {
        int saved = errno;
        close(nullfd);
        errno = saved;
    }
    if (p < 0)
        return -1;
    if (out)
        *out = p;
    return 0;
}

static int run_wait(const char *path, char *const argv[])
{
    int st;
    pid_t r, p;
    if (spawn_prog(path, argv, 0, &p) < 0)
        return -1;
    do {
        r = waitpid(p, &st, 0);
    } while (r < 0 && errno == EINTR);
    if (r < 0)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 | WTERMSIG(st);
}

/* Best-effort start/stop event via /bin/logger. */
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
    if (maxa < 5)
        return 0;
    av[ac++] = (char *)s->path;
    if (strcmp(s->name, "vidmode") == 0) {
        av[ac++] = (char *)"vidmode";
        av[ac++] = (char *)c->vidmode;
    } else if (strcmp(s->name, "timesync") == 0) {
        /* A2-1361: timesync parses its flags and an optional host; the
         * service-name marker the other one-shots get as argv[1] would be
         * read as the host, so it is not passed. Set the clock (-s) and
         * prefer the A2CoGS card when TIMESYNC_COGS=YES, falling back to
         * TIMESYNC_HOST when one is configured. */
        if (c->timesync_cogs)
            av[ac++] = (char *)"--cogs";
        av[ac++] = (char *)"-s";
        if (c->timesync_host[0])
            av[ac++] = (char *)c->timesync_host;
    } else if (strcmp(s->name, "httpd") == 0) {
        /* httpd takes flags only (a bare name is a usage error);
         * port 80 is the server-level default. */
        av[ac++] = (char *)"-p";
        av[ac++] = (char *)"80";
    } else if (strcmp(s->name, "gopherd") == 0) {
        av[ac++] = (char *)"-p";
        av[ac++] = (char *)"70";
    } else if (strcmp(s->name, "getty") == 0) {
        /* getty [-s slot] [BAUD [FRAMING]]: pin slot 2 (the SSC the
         * bench wiring uses) and split GETTY_ARGS into positional
         * words. An empty GETTY_ARGS leaves getty's own 9600 8n1
         * default. The copy is static: build_argv's caller spawns
         * immediately and never retains the pointers. */
        static char args[RC_HOST_MAX];
        char *tok;
        strncpy(args, c->getty_args, sizeof args - 1);
        args[sizeof args - 1] = '\0';
        av[ac++] = (char *)"-s";
        av[ac++] = (char *)"2";
        for (tok = strtok(args, " \t"); tok && ac < maxa - 1;
             tok = strtok(NULL, " \t"))
            av[ac++] = tok;
    } else if (strcmp(s->name, "netd") == 0) {
        /* netd parses its own flags, so it must NOT get the service-name
         * marker the other services take as argv[1]; -t enables the tap
         * a2dump reads (A2-687). */
        av[ac++] = (char *)"-t";
    } else if (strcmp(s->name, "inetd") == 0) {
        /* A2-1246: inetd rejects an unknown argument, so the name marker
         * made `service inetd start` exit with a usage error. It takes no
         * flags from here (its transport follows its --direct/--netd
         * defaults), so argv[1] stays 0. */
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
        if (strcmp(s->name, "timesync") == 0 && !c->timesync_host[0] && !c->timesync_cogs) {
            if (!quiet)
                printf("timesync: no time source configured, skipped\n");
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

static int svc_enabled(const struct rc_service *s, const struct rc_conf *c, int level)
{
    if (!s)
        return 0;
    if (strcmp(s->name, "vidmode") == 0)
        return c->vidmode[0] != '\0';   /* vidmode, unless VIDMODE= */
    return rc_enabled_at(c, level, s->name);
}

/* Effective runlevel at boot: /boot/cmdline runlevel=/single wins over
 * DEFAULT_RUNLEVEL; a missing/unreadable/malformed cmdline is the
 * default (never fails boot). */
static int boot_runlevel(const struct rc_conf *c)
{
    char buf[256];
    int level = 0;

    if (fd_slurp(boot_cmdline_path, buf, sizeof buf) < 0)
        return c->default_runlevel;
    buf[sizeof buf - 1] = '\0';
    if (rc_parse_boot_runlevel(buf, &level) == 0)
        return level;
    return c->default_runlevel;
}

/* A2-1246: is `word` one of /boot/cmdline's whitespace-separated words?
 * Mirrors boot_runlevel's file and tokenization (later words may win, but
 * a flag word is a flag wherever it appears). */
static int boot_word(const char *word)
{
    char buf[256];
    size_t wl = strlen(word);
    int found = 0;

    if (fd_slurp(boot_cmdline_path, buf, sizeof buf) < 0)
        return 0;
    buf[sizeof buf - 1] = '\0';
    {
        const char *p = buf;
        while (*p) {
            const char *w;
            while (*p && (unsigned char)*p <= ' ')
                ++p;
            w = p;
            while (*p && (unsigned char)*p > ' ')
                ++p;
            if ((size_t)(p - w) == wl && strncmp(w, word, wl) == 0)
                found = 1;
        }
    }
    return found;
}

/* Current runlevel: the runlevel file if present, else the boot level. */
static int current_runlevel(const struct rc_conf *c)
{
    char pp[RC_RUNDIR_MAX + 16];
    char b[4];

    if (rc_runlevel_path(pp, sizeof pp) == 0 &&
        fd_slurp(pp, b, sizeof b) > 0 && b[0] >= '1' && b[0] <= '3')
        return b[0] - '0';
    return boot_runlevel(c);
}

static int write_runlevel_file(int level)
{
    char pp[RC_RUNDIR_MAX + 16];

    if (rc_runlevel_path(pp, sizeof pp) != 0)
        return -1;
    return fd_spill_int(pp, level);
}

static int cmd_list(const struct rc_conf *c)
{
    int i, level = current_runlevel(c);
    for (i = 0; i < NSERVICES; ++i) {
        const struct rc_service *s = rc_service_lookup(service_names[i]);
        char pp[RC_PIDPATH_MAX];
        int pid = 0, running = 0;
        if (s && s->daemon && rc_pid_path(s->name, pp, sizeof pp) == 0 &&
            read_pid_file(pp, &pid) == 0 && proc_alive(pid))
            running = 1;
        printf("%-9s %s %s\n", service_names[i],
               svc_enabled(s, c, level) ? "enabled" : "disabled",
               running ? "(running)" : "");
    }
    return 0;
}

/* `service runlevel` | `service runlevel <1|2|3>`: show, or transition
 * by starting/stopping only the delta between the two levels' enabled
 * sets (explicit ENABLE_* overrides apply at both levels), then record
 * the new level. Re-entering the current level is a no-op success. */
static int cmd_runlevel(const struct rc_conf *c, int argc, char *argv[], int argi)
{
    int target, cur, i, rc = 0;

    if (argi + 1 >= argc) {
        printf("runlevel: %d\n", current_runlevel(c));
        return 0;
    }
    if (argi + 2 != argc || rc_runlevel_value(argv[argi + 1], &target) != 0) {
        fprintf(stderr, "service: bad runlevel '%s' (want 1, 2 or 3)\n",
                argv[argi + 1]);
        usage();
        return 2;
    }
    cur = current_runlevel(c);
    if (target == cur) {
        (void)write_runlevel_file(target);
        printf("runlevel: %d (unchanged)\n", target);
        return 0;
    }
    /* stop only what the target does not enable (reverse boot order).
     * getty is exempt from runlevel transitions (P6.17): its start is
     * machine-gated at boot, and `service getty start|stop` is the
     * live control; a runlevel change must not spawn it on a box that
     * failed the boot gate, nor kill a serial console in use. */
    for (i = NSERVICES - 1; i >= 0; --i) {
        const struct rc_service *s = rc_service_lookup(service_names[i]);
        if (s && strcmp(s->name, "getty") != 0 && s->daemon && svc_enabled(s, c, cur) && !svc_enabled(s, c, target))
            (void)do_stop(s, c, 0);
    }
    /* start only what the target newly enables (boot order) */
    for (i = 0; i < NSERVICES; ++i) {
        const struct rc_service *s = rc_service_lookup(service_names[i]);
        if (s && strcmp(s->name, "getty") != 0 && svc_enabled(s, c, target) && !svc_enabled(s, c, cur)) {
            if (do_start(s, c, 0) != 0)
                rc = 1;
        }
    }
    if (write_runlevel_file(target) != 0) {
        fprintf(stderr, "service: cannot record runlevel %d\n", target);
        return 1;
    }
    printf("runlevel: %d\n", target);
    svc_log(c, "runlevel", "change");
    return rc;
}

/* Flip ENABLE_<NAME> in the rc.conf file itself (not just the parsed
 * struct), preserving comments, blank lines and other keys. The service
 * must be a registry entry; anything else was already rejected. */
static int cmd_enable(const char *conf, const char *name, int yes)
{
    static char text[2048], out[2048];
    int n = fd_slurp(conf, text, sizeof text);
    int rc;

    if (n < 0) {
        fprintf(stderr, "service: cannot read %s\n", conf);
        return 1;
    }
    if ((size_t)n >= sizeof text) {
        fprintf(stderr, "service: %s too large to edit\n", conf);
        return 1;
    }
    rc = rc_conf_set_enable(text, name, yes, out, sizeof out);
    if (rc < 0) {
        fprintf(stderr, "service: cannot set ENABLE_%s\n", name);
        return 1;
    }
    if (fd_spill(conf, out) != 0) {
        fprintf(stderr, "service: cannot write %s\n", conf);
        return 1;
    }
    printf("service: %s %s\n", name, yes ? "enabled" : "disabled");
    return 0;
}

/* P6.8: boot-time dirty-superblock policy. FSCK_ON_DIRTY=YES runs
 * /bin/fsck on FSCK_IMAGE (read-only, or `-p` when FSCK_AUTO_REPAIR=YES)
 * and returns 0 when the image is clean or repaired, 1 when it reported a
 * finding without repairing it, and 2 on an operational error. Off by
 * default: prints nothing and returns 0, so a clean boot is unchanged. */
static int cmd_fsck(const struct rc_conf *c)
{
    char *av[4];
    int st;

    if (!c->fsck_on_dirty)
        return 0;
    if (!c->fsck_image[0]) {
        fprintf(stderr, "fsck: FSCK_IMAGE is not set\n");
        return 2;
    }
    av[0] = (char *)"/bin/fsck";
    if (c->fsck_auto_repair) {
        av[1] = (char *)"-p";
        av[2] = (char *)c->fsck_image;
        av[3] = 0;
    } else {
        av[1] = (char *)c->fsck_image;
        av[2] = 0;
    }
    st = run_wait(av[0], av);
    if (st < 0) {
        fprintf(stderr, "fsck: %s: spawn failed\n", c->fsck_image);
        return 2;
    }
    if (st == 0) {
        printf("fsck: %s is clean\n", c->fsck_image);
        return 0;
    }
    if (st == 1) {
        printf("fsck: %s repaired\n", c->fsck_image);
        return 0;
    }
    fprintf(stderr, "fsck: %s: status %d\n", c->fsck_image, st);
    return st == 4 ? 1 : 2;
}

/* P6.17 machine probes for the getty boot gate. Target: the kernel's
 * probed bank count (KSTAT, banks_total includes bank 0) and a slot-2
 * SSC ROM probe. Host tests may set MAUX_TEST_GETTY_BANKS /
 * MAUX_TEST_GETTY_SSC2 to exercise the boot matrix without hardware;
 * unset means "no banks, no SSC", i.e. no autostart. */
static int getty_banks(void)
{
#ifdef SERVICE_HOST
    const char *v = getenv("MAUX_TEST_GETTY_BANKS");
    return v ? atoi(v) : 0;
#else
    struct maux_kstat_sys ks;
    return maux_kstat_sys(&ks) == 0 ? (int)ks.banks_total : 0;
#endif
}

static int getty_ssc2_present(void)
{
#ifdef SERVICE_HOST
    const char *v = getenv("MAUX_TEST_GETTY_SSC2");
    return v && atoi(v) != 0;
#else
    return ssc_present(2);
#endif
}

/* A2-1385: BOOT_VERBOSE=YES -- /etc/rc sources /etc/rc.verbose when this
 * marker exists (the host test overrides the path). */
static const char *boot_marker_path = "/var/run/boot.verbose";

static int cmd_boot(const struct rc_conf *c)
{
    int i, level = boot_runlevel(c);

    if (c->boot_verbose) {
        (void)fd_spill(boot_marker_path, "verbose\n");
    }
    for (i = 0; i < NSERVICES; ++i) {
        const struct rc_service *s = rc_service_lookup(service_names[i]);
        if (!s)
            continue;
        /* getty is machine-gated, not runlevel-gated (P6.17): started
         * only when rc_getty_should_boot() passes for this box. */
        if (strcmp(s->name, "getty") == 0) {
            if (rc_getty_should_boot(c, getty_banks(), getty_ssc2_present()))
                (void)do_start(s, c, 1);
        } else if (svc_enabled(s, c, level)) {
            (void)do_start(s, c, 1);
        }
    }
    /* A2-1246: >= SVC_INETD_AUTO_BANKS probed banks + a chip starts inetd
     * even when the level would leave it off. ENABLE_INETD=NO is an
     * explicit decision and wins; an already-enabled inetd ran above. */
    {
        const struct rc_service *s = rc_service_lookup("inetd");
        if (s && c->exp_inetd != 0 && !svc_enabled(s, c, level) &&
            !boot_word("noinetd") &&
            svc_boot_banks() >= SVC_INETD_AUTO_BANKS && svc_boot_chip())
            (void)do_start(s, c, 1);
    }
    (void)write_runlevel_file(level);
    svc_log(c, "boot", "complete");
    return 0;
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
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
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            boot_cmdline_path = argv[++i];   /* A2-1105: cmdline file */
        } else
            break;
    }
    argi = i;
    if (read_conf_file(conf, &c) != 0) {
        fprintf(stderr, "service: cannot read %s\n", conf);
        return 1;
    }
#ifdef SERVICE_HOST
    {
        const char *mv = getenv("SERVICE_TEST_MARKER");
        if (mv)
            boot_marker_path = mv;
    }
#endif
    if (argi >= argc) {
        usage();
        return 2;
    }
    if (strcmp(argv[argi], "list") == 0)
        return cmd_list(&c);
    if (strcmp(argv[argi], "boot") == 0)
        return cmd_boot(&c);
    if (strcmp(argv[argi], "fsck") == 0)
        return cmd_fsck(&c);
    if (strcmp(argv[argi], "runlevel") == 0)
        return cmd_runlevel(&c, argc, argv, argi);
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

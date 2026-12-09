/* Host test for apps/maux/rc_conf.h (pure /etc/rc.conf parser + registry).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/service_host_test.c
 *       -o /tmp/service_host_test
 *   /tmp/service_host_test [/path/to/gcc-built/service]
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -DSERVICE_HOST \
 *       apps/maux/service_host_test.c -o /tmp/service_host_test_host
 *   /tmp/service_host_test_host   # parser checks only, host pid bound
 *
 * Without the service binary only the parser checks run; with it, the
 * launch checks also run (instant-exit, missing binary, full lifecycle).
 * Launch daemons are real host binaries (/bin/sleep, /bin/true) pointed at
 * by SERVICE_TEST_BIN_INETD -- no /bin writes, no product changes.
 */
#if !defined(__MOS__) && !defined(__llvm_mos__)
#define _POSIX_C_SOURCE 200809L
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "rc_conf.h"

static int checks, fails;   /* reap_daemons/count_daemon_procs are above */

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

static const char *SVCBIN;
static char TDIR[128];

/* A2-611: every pid file the suite causes the service binary to write goes
 * into this private mkdtemp directory, never the real /tmp/<name>.pid. Two
 * concurrent runs therefore cannot race. */
static char PDIR[128];

/* Stop and reap the daemon the suite started, and remove its pid file.
 * Safe to call at any point, including when nothing is running. */
static int daemon_pid(void)
{
    char pp[192];
    FILE *f;
    int pid = 0;

    if (!PDIR[0])
        return 0;
    snprintf(pp, sizeof pp, "%s/inetd.pid", PDIR);
    f = fopen(pp, "r");
    if (!f)
        return 0;
    if (fscanf(f, "%d", &pid) != 1)
        pid = 0;
    fclose(f);
    return pid;
}

static void reap_daemons(void)
{
    char pp[192];
    int pid = daemon_pid();

    if (pid > 0 && pid != (int)getpid()) {
        int i;
        kill(pid, SIGTERM);
        for (i = 0; i < 5; ++i) {
            if (kill(pid, 0) != 0)
                break;
            sleep(1);
        }
        if (kill(pid, 0) == 0)
            kill(pid, SIGKILL);          /* a zombie init has not reaped */
    }
    if (PDIR[0]) {
        snprintf(pp, sizeof pp, "%s/inetd.pid", PDIR);
        unlink(pp);
    }
}

/* Count the suite's own daemon processes by scanning /proc (no shell):
 * the hook launches /bin/sleep with the distinctive argument 611. */
static int count_daemon_procs(void)
{
    static const char want[] = "/bin/sleep\0611";
    DIR *d = opendir("/proc");
    struct dirent *e;
    int n = 0;

    if (!d)
        return -1;
    while ((e = readdir(d)) != 0) {
        char cp[512];
        int fd, r;
        if (e->d_name[0] < '0' || e->d_name[0] > '9')
            continue;
        snprintf(cp, sizeof cp, "/proc/%s/cmdline", e->d_name);
        fd = open(cp, O_RDONLY);
        if (fd < 0)
            continue;
        r = (int)read(fd, cp, sizeof cp);
        close(fd);
        if (r >= (int)sizeof want && memcmp(cp, want, sizeof want - 1) == 0)
            ++n;
    }
    closedir(d);
    return n;
}

static void twrite(const char *rel, const char *content)
{
    char p[192];
    unsigned i = 0;
    int fd, n = 0;
    while (TDIR[i]) {
        p[i] = TDIR[i];
        ++i;
    }
    while (*rel && i + 1 < sizeof p)
        p[i++] = *rel++;
    p[i] = '\0';
    while (content[n])
        ++n;
    fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        if (write(fd, content, (unsigned)n) != n) {
        }
        close(fd);
    }
}

/* run service with captured stdout/stderr; returns exit status */
static int run_svc(char *const args[], const char *oname, const char *ename)
{
    char ob[192], eb[192];
    unsigned i = 0;
    int ofd, efd, st;
    pid_t c;
    while (TDIR[i]) {
        ob[i] = TDIR[i];
        eb[i] = TDIR[i];
        ++i;
    }
    {
        unsigned j = 0;
        while (oname[j] && i + 1 < sizeof ob)
            ob[i++] = oname[j++];
        ob[i] = '\0';
        i = 0;
        while (TDIR[i]) {
            eb[i] = TDIR[i];
            ++i;
        }
        j = 0;
        while (ename[j] && i + 1 < sizeof eb)
            eb[i++] = ename[j++];
        eb[i] = '\0';
    }
    ofd = open(ob, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    efd = open(eb, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (ofd < 0 || efd < 0)
        return -999;
    c = fork();
    if (c < 0)
        return -998;
    if (c == 0) {
        dup2(ofd, 1);
        dup2(efd, 2);
        close(ofd);
        close(efd);
        execv(SVCBIN, args);
        _exit(127);
    }
    close(ofd);
    close(efd);
    while (waitpid(c, &st, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(st))
        return -997;
    return WEXITSTATUS(st);
}

static int tread(const char *rel, char *dst, unsigned cap)
{
    char p[192];
    unsigned i = 0;
    int fd, n;
    while (TDIR[i]) {
        p[i] = TDIR[i];
        ++i;
    }
    while (*rel && i + 1 < sizeof p)
        p[i++] = *rel++;
    p[i] = '\0';
    fd = open(p, O_RDONLY);
    if (fd < 0)
        return -1;
    n = (int)read(fd, dst, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    dst[n] = '\0';
    return n;
}

static int has(const char *hay, const char *needle)
{
    unsigned i, j;
    if (!*needle)
        return 1;
    for (i = 0; hay[i]; ++i) {
        for (j = 0; needle[j] && hay[i + j] == needle[j]; ++j) {
        }
        if (!needle[j])
            return 1;
    }
    return 0;
}

static void test_enable(void)
{
    /* rc_conf_set_enable: toggle in place, preserve the rest, append
     * when absent. All through the real header, so the target links the
     * same code service.c calls. */
    static const char base[] =
        "# sample rc.conf\n"
        "VIDMODE=80\n"
        "\n"
        "ENABLE_INETD=NO  # local only\n"
        "TIMESYNC_HOST=127.0.0.1:37\n";
    static char mid[512], out[512];
    struct rc_conf c;
    int n;

    n = rc_conf_set_enable(base, "inetd", 1, mid, sizeof mid);
    check(n > 0 && has(mid, "ENABLE_INETD=YES") && has(mid, "# local only") &&
              has(mid, "VIDMODE=80") && has(mid, "TIMESYNC_HOST=127.0.0.1:37") &&
              !has(mid, "ENABLE_INETD=NO"),
          "enable: NO->YES keeps comments and neighbours");
    n = rc_conf_set_enable(mid, "inetd", 0, out, sizeof out);
    check(n > 0 && has(out, "ENABLE_INETD=NO # local only"),
          "enable: YES->NO rewrites in place, comment kept");
    n = rc_conf_set_enable(out, "crond", 1, mid, sizeof mid);
    check(n > 0 && has(mid, "ENABLE_CROND=YES") && has(mid, "ENABLE_INETD=NO"),
          "enable: absent key appended, rest untouched");
    check(rc_conf_parse(mid, &c) == 0 && c.enable_crond == 1 && c.enable_inetd == 0,
          "enable: edited file re-parses with the new values");
    n = rc_conf_set_enable("ENABLE_TIMESYNC=yes\n", "timesync", 0, out, sizeof out);
    check(n > 0 && has(out, "ENABLE_TIMESYNC=NO"),
          "enable: lowercase value canonicalised to upper case");
    n = rc_conf_set_enable("enable_inetd = no\n", "INETD", 1, out, sizeof out);
    check(n > 0 && has(out, "ENABLE_INETD=YES"),
          "enable: key match is case-insensitive, spacing normalised");
    check(rc_conf_set_enable(base, "../x", 1, out, sizeof out) < 0,
          "enable: traversal name rejected");
    check(rc_conf_set_enable(base, "", 1, out, sizeof out) < 0,
          "enable: empty name rejected");
    check(rc_conf_set_enable(base, "abcdefghijk", 1, out, sizeof out) < 0,
          "enable: too-long name rejected");
    check(rc_conf_set_enable(base, "inetd", 1, out, 10) < 0,
          "enable: tiny output buffer fails instead of truncating");
    {
        /* no trailing newline in: still valid out, key appended cleanly */
        static const char nonl[] = "VIDMODE=80";
        n = rc_conf_set_enable(nonl, "crond", 0, out, sizeof out);
        check(n > 0 && has(out, "VIDMODE=80\nENABLE_CROND=NO\n"),
              "enable: unterminated input gains exactly one newline");
    }
    {
        /* a commented-out key does not count: the live key is appended */
        static const char commented[] = "# ENABLE_INETD=YES\nVIDMODE=80\n";
        n = rc_conf_set_enable(commented, "inetd", 1, out, sizeof out);
        check(n > 0 && has(out, "# ENABLE_INETD=YES") && has(out, "\nENABLE_INETD=YES\n"),
              "enable: commented key left alone, live key appended");
    }
}

static void test_launch(void)
{
    /* A2-602 item 2: instant-exit, missing binary, full lifecycle. */
    static char rcc[192], out[512], err[512];
    unsigned i = 0;
    int r;
    /* A2-611: -p PDIR -- the private mkdtemp pid-file directory. */
    char *a_status[] = { "service", "-f", "RC", "-p", PDIR, "inetd", "status", 0 };
    char *a_start[] = { "service", "-f", "RC", "-p", PDIR, "inetd", "start", 0 };
    char *a_stop[] = { "service", "-f", "RC", "-p", PDIR, "inetd", "stop", 0 };
    char *a_restart[] = { "service", "-f", "RC", "-p", PDIR, "inetd", "restart", 0 };
    char *a_unk[] = { "service", "-f", "RC", "-p", PDIR, "nosuch", "start", 0 };
    int nbefore = count_daemon_procs();
    while (TDIR[i]) {
        rcc[i] = TDIR[i];
        ++i;
    }
    rcc[i++] = '/';
    rcc[i++] = 'r';
    rcc[i++] = 'c';
    rcc[i] = '\0';
    a_status[2] = rcc;
    a_start[2] = rcc;
    a_stop[2] = rcc;
    a_restart[2] = rcc;
    a_unk[2] = rcc;
    twrite("/rc", "VIDMODE=80\n");

    /* unknown service: non-zero, no pidfile */
    r = run_svc(a_unk, "/o.txt", "/e.txt");
    tread("/e.txt", err, sizeof err);
    check(r != 0 && has(err, "unknown service"), "unknown service non-zero");

    /* missing binary via hook: non-zero, and no pidfile is created */
    reap_daemons();
    setenv("SERVICE_TEST_BIN_INETD", "/nonexistent/binary", 1);
    r = run_svc(a_start, "/o.txt", "/e.txt");
    tread("/e.txt", err, sizeof err);
    check(r != 0, "missing binary start non-zero");
    {
        char pdd[192];
        int fd;
        snprintf(pdd, sizeof pdd, "%s/inetd.pid", PDIR);
        fd = open(pdd, O_RDONLY);
        check(fd < 0, "no pidfile after failed start");
        if (fd >= 0)
            close(fd);
    }
    r = run_svc(a_status, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 3 && has(out, "stopped"), "missing binary leaves stopped");

    /* instant-exit child: started, then stopped */
    setenv("SERVICE_TEST_BIN_INETD", "/bin/true", 1);
    r = run_svc(a_start, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 0 && has(out, "started (pid "), "instant-exit reports started");
    {
        int tries, ok = 0;
        for (tries = 0; tries < 5 && !ok; ++tries) {
            /* reap window: the exited child is briefly a zombie */
            r = run_svc(a_status, "/o.txt", "/e.txt");
            tread("/o.txt", out, sizeof out);
            if (r == 3 && has(out, "stopped"))
                ok = 1;
            else
                sleep(1);
        }
        check(ok, "instant-exit leaves stopped");
    }

    /* full lifecycle on a real short-lived daemon */
    /* 611 s: distinctive, so the leak count cannot pick up a stray
     * /bin/sleep from another task. */
    setenv("SERVICE_TEST_BIN_INETD", "/bin/sleep 611", 1);
    r = run_svc(a_status, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 3 && has(out, "stopped"), "lifecycle: initial stopped=3");
    r = run_svc(a_start, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 0 && has(out, "started (pid "), "lifecycle: start ok");
    r = run_svc(a_start, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 0 && has(out, "running (pid "), "lifecycle: dup idempotent");
    r = run_svc(a_restart, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 0 && has(out, "started (pid "), "lifecycle: restart ok");
    r = run_svc(a_stop, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 0 && has(out, "stopped"), "lifecycle: stop ok");
    r = run_svc(a_status, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 3 && has(out, "stopped"), "lifecycle: final stopped=3");

    /* stale pidfile cleanup: garbage + dead pid, then start works */
    twrite("/stale-check", "x");
    {
        char pp[192];
        int fd;
        /* write garbage then a dead pid into the PRIVATE pidfile path */
        snprintf(pp, sizeof pp, "%s/inetd.pid", PDIR);
        fd = open(pp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            if (write(fd, "not-a-pid\n", 10) != 10) {
            }
            close(fd);
        }
    }
    r = run_svc(a_status, "/o.txt", "/e.txt");
    check(r == 3, "garbage pidfile reads stopped");
    {
        char pp2[192];
        int fd;
        snprintf(pp2, sizeof pp2, "%s/inetd.pid", PDIR);
        fd = open(pp2, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            if (write(fd, "4000000000\n", 11) != 11) {
            }
            close(fd);
        }
    }
    r = run_svc(a_start, "/o.txt", "/e.txt");
    tread("/o.txt", out, sizeof out);
    check(r == 0 && has(out, "started (pid "), "stale pid cleaned on start");
    r = run_svc(a_stop, "/o.txt", "/e.txt");
    check(r == 0, "stop after stale cleans up");

    /* A2-611: the suite stops and reaps every daemon it started, and the
     * process count is back where it began on the success and the failure
     * path alike (atexit covers an early return). */
    reap_daemons();
    check(count_daemon_procs() == nbefore,
          "no leaked daemons (before/after process count)");
}

int main(int argc, char *argv[])
{
    struct rc_conf c;
    const struct rc_service *s;
    char pp[RC_PIDPATH_MAX];
    int pid;

    /* scratch dir for launch-test logs (getpid-suffixed, no clashes) */
    {
        int i = 0;
        long v = (long)getpid();
        char rb[24];
        int k = 0;
        const char *t = "/tmp/svctest-";
        while (t[i] && i < 110) {
            TDIR[i] = t[i];
            ++i;
        }
        while (v > 0 && k < 23) {
            rb[k++] = (char)('0' + v % 10);
            v /= 10;
        }
        if (!k)
            rb[k++] = '0';
        while (k-- > 0 && i < 120)
            TDIR[i++] = rb[k];
        TDIR[i] = '\0';
        mkdir(TDIR, 0755);
    }
    SVCBIN = argc > 1 ? argv[1] : 0;

    /* A2-611: a private mkdtemp pid-file directory. The launch checks run
     * only with a service binary, but the directory is made either way so
     * every path that touches a pid file is inside it. */
    {
        char tmpl[] = "/tmp/svctest-pid-XXXXXX";
        if (mkdtemp(tmpl)) {
            unsigned k = 0;
            while (tmpl[k] && k + 1 < sizeof PDIR) {
                PDIR[k] = tmpl[k];
                ++k;
            }
            PDIR[k] = '\0';
        }
    }
    atexit(reap_daemons);

    /* defaults */
    rc_conf_defaults(&c);
    check(strcmp(c.vidmode, "80") == 0 && c.enable_dmesg == 1 &&
              c.enable_timesync == 0 && c.enable_inetd == 0 && c.enable_crond == 0 &&
              c.timesync_host[0] == '\0' && c.syslog_host[0] == '\0', "defaults");

    /* comments / quotes / whitespace / unknown key */
    check(rc_conf_parse("# c\n\n  VIDMODE = 40  # inline\nENABLE_TIMESYNC=yes\n"
                        "ENABLE_INETD=\"YES\"\nTIMESYNC_HOST='127.0.0.1:37'\n"
                        "UNKNOWN=x\n", &c) == 0, "parse returns 0");
    check(strcmp(c.vidmode, "40") == 0, "VIDMODE=40 (trimmed)");
    check(c.enable_timesync == 1, "ENABLE_TIMESYNC=yes");
    check(c.enable_inetd == 1, "ENABLE_INETD=\"YES\" (double quotes stripped)");
    {
        /* separate struct: rc_conf_parse resets to defaults first, so this
         * must not reuse the fixture under test below. */
        struct rc_conf c2;
        check(rc_conf_parse("ENABLE_CROND=YES\n", &c2) == 0 && c2.enable_crond == 1,
              "ENABLE_CROND parses (default off)");
    }
    check(strcmp(c.timesync_host, "127.0.0.1:37") == 0, "single-quoted host stripped");
    check(c.enable_dmesg == 1, "unknown key ignored; defaults preserved");

    /* bool parsing */
    check(rc_bool("YES") == 1 && rc_bool("no") == 0 && rc_bool("1") == 1 &&
              rc_bool("0") == 0 && rc_bool("true") == 1 && rc_bool("FALSE") == 0 &&
              rc_bool("maybe") == -1, "bool parsing (yes/no/1/0/true/false/-1)");

    /* VIDMODE validation */
    check(rc_conf_parse("VIDMODE=50\n", &c) != 0, "VIDMODE=50 rejected");
    check(rc_conf_parse("VIDMODE=80\n", &c) == 0 && strcmp(c.vidmode, "80") == 0,
          "VIDMODE=80 ok");
    check(rc_conf_parse("ENABLE_DMESG=perhaps\n", &c) != 0, "bad bool rejected");

    /* malformed line */
    check(rc_conf_parse("NOPE\n", &c) != 0, "line without '=' rejected");

    /* service lookup + traversal rejection */
    s = rc_service_lookup("inetd");
    check(s && s->daemon && strcmp(s->path, "/bin/inetd") == 0, "inetd daemon descriptor");
    s = rc_service_lookup("dmesg");
    check(s && s->one_shot, "dmesg one-shot descriptor");
    s = rc_service_lookup("timesync");
    check(s && s->one_shot, "timesync one-shot descriptor");
    s = rc_service_lookup("vidmode");
    check(s && s->one_shot, "vidmode one-shot descriptor");
    s = rc_service_lookup("crond");
    check(s && s->daemon && strcmp(s->path, "/bin/crond") == 0, "crond daemon descriptor");

    test_enable();
    check(rc_service_lookup("../x") == 0, "traversal '../x' rejected");
    check(rc_service_lookup("") == 0, "empty name rejected");
    check(rc_service_lookup("abcdefghijk") == 0, "too-long name (11) rejected");
    check(rc_service_lookup("bogus") == 0, "unknown name rejected");

    /* pid path */
    check(rc_pid_path("inetd", pp, sizeof pp) == 0 &&
              strcmp(pp, "/tmp/inetd.pid") == 0, "pid path = /tmp/inetd.pid");
    check(strlen(strrchr(pp, '/') + 1) <= 15, "pid basename <= 15 (ProDOS-legal)");
    check(rc_pid_path("../x", pp, sizeof pp) != 0, "pid path traversal rejected");
    /* A2-611: the -p run-dir override. Restore the default afterwards so
     * the checks below still see SVC_RUN_DIR. */
    if (PDIR[0]) {
        char q[RC_PIDPATH_MAX];
        check(rc_set_run_dir(PDIR) == 0 && rc_pid_path("inetd", q, sizeof q) == 0 &&
                  strncmp(q, PDIR, strlen(PDIR)) == 0,
              "run dir override (-p)");
        check(rc_set_run_dir("") != 0, "empty -p rejected");
        check(rc_set_run_dir(SVC_RUN_DIR) == 0, "run dir restored");
    }

    /* pid parse */
    check(rc_parse_pid("42\n", &pid) == 0 && pid == 42, "pid 42 (trailing NL)");
    check(rc_parse_pid("0", &pid) != 0, "pid 0 rejected");
    check(rc_parse_pid("-1", &pid) != 0, "pid -1 rejected");
    check(rc_parse_pid("abc", &pid) != 0, "pid abc rejected");
#ifdef SERVICE_HOST
    /* A2-611 / A2-610 F1: on the host a pid is a native pid_t, so any
     * positive value is valid -- the 32767 bound is a target bound. */
    check(rc_parse_pid("1319909\n", &pid) == 0 && pid == 1319909,
          "pid 1319909 ok on host");
    check(rc_parse_pid("4194304", &pid) == 0 && pid == 4194304,
          "pid 4194304 ok on host (Linux default pid_max)");
#else
    check(rc_parse_pid("32767", &pid) == 0 && pid == 32767, "pid 32767 ok");
    check(rc_parse_pid("32768", &pid) != 0, "pid > 32767 rejected (target)");
#endif

    if (SVCBIN)
        test_launch();
    else
        printf("note: no service binary given, launch checks skipped\n");

    if (fails)
        printf("service-host-test: %d FAILURES\n", fails);
    else
        printf("service-host-test: ALL PASS\n");
    return fails != 0;
}

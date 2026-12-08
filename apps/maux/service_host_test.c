/* Host test for apps/maux/rc_conf.h (pure /etc/rc.conf parser + registry).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/service_host_test.c
 *       -o /tmp/service_host_test
 *   /tmp/service_host_test [/path/to/gcc-built/service]
 *
 * Without the service binary only the parser checks run; with it, the
 * launch checks also run (instant-exit, missing binary, full lifecycle).
 * Launch daemons are real host binaries (/bin/sleep, /bin/true) pointed at
 * by SERVICE_TEST_BIN_INETD -- no /bin writes, no product changes.
 */
#if !defined(__MOS__) && !defined(__llvm_mos__)
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "rc_conf.h"

static int checks, fails;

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

static void test_launch(void)
{
    /* A2-602 item 2: instant-exit, missing binary, full lifecycle. */
    static char rcc[192], out[512], err[512];
    unsigned i = 0;
    int r;
    char *a_status[] = { "service", "-f", "RC", "inetd", "status", 0 };
    char *a_start[] = { "service", "-f", "RC", "inetd", "start", 0 };
    char *a_stop[] = { "service", "-f", "RC", "inetd", "stop", 0 };
    char *a_restart[] = { "service", "-f", "RC", "inetd", "restart", 0 };
    char *a_unk[] = { "service", "-f", "RC", "nosuch", "start", 0 };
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
    unlink("/tmp/inetd.pid");
    setenv("SERVICE_TEST_BIN_INETD", "/nonexistent/binary", 1);
    r = run_svc(a_start, "/o.txt", "/e.txt");
    tread("/e.txt", err, sizeof err);
    check(r != 0, "missing binary start non-zero");
    {
        int fd = open("/tmp/inetd.pid", O_RDONLY);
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
    setenv("SERVICE_TEST_BIN_INETD", "/bin/sleep 30", 1);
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
        unsigned k = 0;
        int fd;
        const char *pd = "/tmp/inetd.pid";
        (void)pd;
        while (TDIR[k]) {
            pp[k] = TDIR[k];
            ++k;
        }
        {
            const char *s = "/pdlink";
            int m = 0;
            while (s[m] && k + 1 < sizeof pp)
                pp[k++] = s[m++];
            pp[k] = '\0';
        }
        /* write garbage then a dead pid into the REAL pidfile path */
        fd = open("/tmp/inetd.pid", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            if (write(fd, "not-a-pid\n", 10) != 10) {
            }
            close(fd);
        }
    }
    r = run_svc(a_status, "/o.txt", "/e.txt");
    check(r == 3, "garbage pidfile reads stopped");
    {
        int fd = open("/tmp/inetd.pid", O_WRONLY | O_CREAT | O_TRUNC, 0644);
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
    unlink("/tmp/inetd.pid");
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

    /* defaults */
    rc_conf_defaults(&c);
    check(strcmp(c.vidmode, "80") == 0 && c.enable_dmesg == 1 &&
              c.enable_timesync == 0 && c.enable_inetd == 0 &&
              c.timesync_host[0] == '\0' && c.syslog_host[0] == '\0', "defaults");

    /* comments / quotes / whitespace / unknown key */
    check(rc_conf_parse("# c\n\n  VIDMODE = 40  # inline\nENABLE_TIMESYNC=yes\n"
                        "ENABLE_INETD=\"YES\"\nTIMESYNC_HOST='127.0.0.1:37'\n"
                        "UNKNOWN=x\n", &c) == 0, "parse returns 0");
    check(strcmp(c.vidmode, "40") == 0, "VIDMODE=40 (trimmed)");
    check(c.enable_timesync == 1, "ENABLE_TIMESYNC=yes");
    check(c.enable_inetd == 1, "ENABLE_INETD=\"YES\" (double quotes stripped)");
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
    check(rc_service_lookup("../x") == 0, "traversal '../x' rejected");
    check(rc_service_lookup("") == 0, "empty name rejected");
    check(rc_service_lookup("abcdefghijk") == 0, "too-long name (11) rejected");
    check(rc_service_lookup("bogus") == 0, "unknown name rejected");

    /* pid path */
    check(rc_pid_path("inetd", pp, sizeof pp) == 0 &&
              strcmp(pp, "/tmp/inetd.pid") == 0, "pid path = /tmp/inetd.pid");
    check(strlen(strrchr(pp, '/') + 1) <= 15, "pid basename <= 15 (ProDOS-legal)");
    check(rc_pid_path("../x", pp, sizeof pp) != 0, "pid path traversal rejected");

    /* pid parse */
    check(rc_parse_pid("42\n", &pid) == 0 && pid == 42, "pid 42 (trailing NL)");
    check(rc_parse_pid("0", &pid) != 0, "pid 0 rejected");
    check(rc_parse_pid("-1", &pid) != 0, "pid -1 rejected");
    check(rc_parse_pid("abc", &pid) != 0, "pid abc rejected");
    check(rc_parse_pid("32767", &pid) == 0 && pid == 32767, "pid 32767 ok");
    check(rc_parse_pid("32768", &pid) != 0, "pid > 32767 rejected");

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

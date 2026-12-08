/* Host test for apps/maux/rc_conf.h (pure /etc/rc.conf parser + registry).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/service_host_test.c
 *       && ./a.out
 */
#include <stdio.h>
#include <string.h>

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

int main(void)
{
    struct rc_conf c;
    const struct rc_service *s;
    char pp[RC_PIDPATH_MAX];
    int pid;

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

    if (fails)
        printf("service-host-test: %d FAILURES\n", fails);
    else
        printf("service-host-test: ALL PASS\n");
    return fails != 0;
}

/* rc_login_host_test.c -- rc_login.h on the host (A2-1616). */
#include <stdio.h>
#include <string.h>

/* Point the file reader at a scratch file so rl_login_required() itself is
 * exercised too (the guest path is an /etc/rc.conf macro). */
static char rl_conf_path[512];         /* A2-1698: $TMPDIR, set in main */
#define RL_RC_CONF rl_conf_path

#include "rc_login.h"
#include "host_tmpdir.h"           /* A2-1698 */

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

/* Scan one text and return -1 (no assignment), 0 (NO) or 1 (YES). */
static int scan(const char *text)
{
    struct rl_scan s;
    const unsigned char *p = (const unsigned char *)text;

    rl_scan_init(&s);
    for (; *p; ++p) {
        rl_scan_feed(&s, *p);
        if (s.found)
            return s.yes ? 1 : 0;
    }
    rl_scan_finish(&s);
    return s.found ? (s.yes ? 1 : 0) : -1;
}

static void put_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");

    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

int main(void)
{
    snprintf(rl_conf_path, sizeof rl_conf_path, "%s/a2-rc-login-host-test.conf", host_tmpdir());
    CHECK(scan("") == -1, "empty text has no assignment");
    CHECK(scan("VIDMODE=80\n") == -1, "an absent key stays unset");
    CHECK(scan("LOGIN_REQUIRED=YES\n") == 1, "YES");
    CHECK(scan("LOGIN_REQUIRED=NO\n") == 0, "NO");
    CHECK(scan("LOGIN_REQUIRED=1\n") == 1, "1");
    CHECK(scan("LOGIN_REQUIRED=0\n") == 0, "0");
    CHECK(scan("LOGIN_REQUIRED=true\n") == 1, "true");
    CHECK(scan("LOGIN_REQUIRED=false\n") == 0, "false");
    CHECK(scan("LOGIN_REQUIRED=on\n") == 1, "on");
    CHECK(scan("LOGIN_REQUIRED=off\n") == 0, "off");
    CHECK(scan("login_required=yes\n") == 1, "the key is case-insensitive");
    CHECK(scan("LOGIN_REQUIRED=YeS\n") == 1, "the value is case-insensitive");
    CHECK(scan("LOGIN_REQUIRED = YES\n") == 1, "spaces around '=' are fine");
    CHECK(scan("  LOGIN_REQUIRED=NO\n") == 0, "leading blanks are fine");
    CHECK(scan("LOGIN_REQUIRED=YES") == 1, "a value at EOF counts");
    CHECK(scan("LOGIN_REQUIRED=NO") == 0, "a NO value at EOF counts");
    CHECK(scan("LOGIN_REQUIRED=YES\nLOGIN_REQUIRED=NO\n") == 1,
          "the first assignment wins");
    CHECK(scan("LOGIN_REQUIRED=maybe\nLOGIN_REQUIRED=YES\n") == 1,
          "a malformed value is skipped, not fatal");
    CHECK(scan("LOGIN_REQUIRED=\nLOGIN_REQUIRED=NO\n") == 0,
          "an empty value is skipped");
    CHECK(scan("LOGIN_REQUIRED=123456789\nLOGIN_REQUIRED=YES\n") == 1,
          "an over-long value is skipped");
    CHECK(scan("LOGIN_REQUIRED=YES # local\n") == 1, "an inline comment ends it");
    CHECK(scan("# LOGIN_REQUIRED=YES\nLOGIN_REQUIRED=NO\n") == 0,
          "a commented-out key does not count");
    CHECK(scan("XLOGIN_REQUIRED=YES\n") == -1, "a prefixed key does not match");
    CHECK(scan("LOGIN_REQUIREDX=YES\n") == -1, "a suffixed key does not match");
    CHECK(scan("LOGIN_REQUIRED=Y\n") == -1, "a partial value is not a bool");
    CHECK(scan("\xccOGIN_REQUIRED=YES\r") == 1,
          "high-bit text with CR line ends still scans");

    put_file(RL_RC_CONF, "LOGIN_REQUIRED=YES\n");
    CHECK(rl_login_required() == 1, "file reader: YES");
    put_file(RL_RC_CONF, "LOGIN_REQUIRED=NO\n");
    CHECK(rl_login_required() == 0, "file reader: NO");
    put_file(RL_RC_CONF, "VIDMODE=80\n");
    CHECK(rl_login_required() == 0, "file reader: absent key is NO");
    unlink(RL_RC_CONF);
    CHECK(rl_login_required() == 0, "file reader: missing file is NO");

    printf("rc_login: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

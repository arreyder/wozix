/* utmp_host_test.c -- the /var/run/utmp record lifecycle on the HOST
 * (A2-1616: local-console tty1-tty4 and inetd telnet ptysN sessions must
 * be added and removed without leaking stale entries). */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define UTMP_PATH0 "/tmp/wozix-utmp-host-0"
#define UTMP_PATH1 "/tmp/wozix-utmp-host-1"

#include "utmp.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static void zap(void)
{
    unlink(UTMP_PATH0);
    unlink(UTMP_PATH1);
}

static void fill(struct utmp_ent *e, const char *line, unsigned char pid,
                 const char *user, unsigned long login)
{
    memset(e, 0, sizeof *e);
    e->type = UT_USER;
    e->pid = pid;
    e->getty = 7;
    strncpy(e->line, line, UT_LINE - 1);
    strncpy(e->user, user, UT_NAME - 1);
    e->login = login;
    e->nomsg = 1;
}

int main(void)
{
    struct utmp_ent e, out[UT_MAX];
    const char *p;
    char line[UT_LINE];
    int n, i;

    zap();
    CHECK(ut_read_any(out, UT_MAX) == -1, "no utmp at all reads -1");

    fill(&e, "tty1", 12, "root", 1700000000UL);
    p = ut_write(&e);
    CHECK(p != 0 && strcmp(p, UTMP_PATH0) == 0, "the first write lands on path 0");
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 1, "one record reads back");
    if (n == 1) {
        CHECK(out[0].pid == 12 && strcmp(out[0].line, "tty1") == 0 &&
              strcmp(out[0].user, "root") == 0,
              "type/pid/line/user survive the codec");
        CHECK(out[0].getty == 7, "the getty session id survives the codec");
        CHECK(out[0].login == 1700000000UL, "the login time survives the codec");
        CHECK(out[0].nomsg == 1, "the mesg bit survives the codec");
    }

    fill(&e, "ptys0", 13, "root", 1700000001UL);
    ut_write(&e);
    fill(&e, "ttya0", 14, "root", 1700000002UL);
    ut_write(&e);
    CHECK(ut_read_any(out, UT_MAX) == 3,
          "console, telnet and serial records coexist");

    fill(&e, "ptys0", 15, "root", 1700000003UL);
    ut_write(&e);
    CHECK(ut_read_any(out, UT_MAX) == 3, "rewriting a line does not duplicate it");

    ut_update(UTMP_PATH0, "ptys0", 0);
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 2, "removing a line drops just that record");
    for (i = 0; i < n; i++)
        CHECK(strcmp(out[i].line, "ptys0") != 0, "no ptys0 record is left");

    ut_pty_line(line, 0);
    CHECK(strcmp(line, "ptys0") == 0, "pty pair 0 is ptys0");
    ut_pty_line(line, 3);
    CHECK(strcmp(line, "ptys3") == 0, "pty pair 3 is ptys3");
    ut_pty_line(line, -1);
    CHECK(strcmp(line, "ptys") == 0, "an out-of-range pair yields the bare stem");

    for (i = 0; i < 50; i++) {
        fill(&e, "ptys1", (unsigned char)(20 + (i & 7)), "root", 0);
        p = ut_write(&e);
        ut_update(p, "ptys1", 0);
    }
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 2, "50 add/remove cycles leave only the standing records");

    ut_update(UTMP_PATH0, "tty1", 0);
    ut_update(UTMP_PATH0, "ttya0", 0);
    CHECK(ut_read_any(out, UT_MAX) == 0, "an emptied utmp reads as 0, not -1");
    zap();

    mkdir(UTMP_PATH0, 0777);
    fill(&e, "ptys2", 30, "root", 0);
    p = ut_write(&e);
    CHECK(p != 0 && strcmp(p, UTMP_PATH1) == 0,
          "an unwritable path 0 falls back to the Minix path");
    CHECK(ut_read_any(out, UT_MAX) == 1, "the fallback record reads back");
    ut_update(UTMP_PATH1, "ptys2", 0);
    rmdir(UTMP_PATH0);
    zap();

    /* A2-1616: the compact inetd pair (append + in-place zero). */
    fill(&e, "tty1", 40, "root", 1);
    p = ut_write(&e);
    fill(&e, "ptys1", 41, "root", 0);
    CHECK(ut_append(&e) != 0, "ut_append writes the telnet record");
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 2, "the appended record coexists with the rewrite path");
    CHECK(ut_drop(p, "ptys1") == 1, "ut_drop finds the line");
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 1 && strcmp(out[0].line, "tty1") == 0,
          "a zeroed record is not a session");
    CHECK(ut_drop(p, "ptys1") == 0, "dropping a gone line is a no-op");

    for (i = 0; i < 50; i++) {
        fill(&e, "ptys1", 42, "root", 0);
        ut_append(&e);
        CHECK(ut_drop(p, "ptys1") == 1, "cycle drop finds its record");
    }
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 1 && strcmp(out[0].line, "tty1") == 0,
          "50 append/drop cycles leak no live session");
    fill(&e, "ptys3", 43, "root", 2);
    ut_write(&e);                       /* a full rewrite compacts the holes */
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 2 && strcmp(out[1].line, "ptys3") == 0,
          "the next full rewrite compacts the zeroed holes");
    zap();

    printf("utmp: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

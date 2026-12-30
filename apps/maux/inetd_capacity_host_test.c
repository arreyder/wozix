/* Host test for apps/maux/inetd_capacity.h (A2-3525 admission policy).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/inetd_capacity_host_test.c
 *       && ./a.out
 */
#include <stdio.h>
#include <string.h>

#include "inetd_capacity.h"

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

static struct inetd_capacity_snapshot base(void)
{
    struct inetd_capacity_snapshot s;

    memset(&s, 0, sizeof s);
    s.max_sessions = 2;
    s.reserve_sockets = 1;
    s.reserve_pipes = 0;
    s.sessions = 0;
    s.listener_open = 1;
    s.telnet = 1;
    s.oft_used = 7;
    s.oft_max = 16;
    s.pipes_used = 4;
    s.pipes_max = 8;
    s.fds_used = 4;
    s.fds_max = 8;
    s.banks_free = 10;
    s.banks_lazy = 1;
    s.banks_ok = 1;
    s.sockets_used = 0;
    s.sockets_max = 4;
    s.ptys_free = 2;
    return s;
}

static const char *refuse(const struct inetd_capacity_snapshot *s)
{
    const char *why = 0;

    if (inetd_capacity_admit(s, &why))
        return 0;
    return why ? why : "?";
}

static int is_refused(const struct inetd_capacity_snapshot *s, const char *why)
{
    const char *got = refuse(s);

    return got && strcmp(got, why) == 0;
}

int main(void)
{
    struct inetd_capacity_snapshot s;

    /* Quota validation precedes binding. */
    check(inetd_quota_valid(2, 1), "default quota 2+1 accepted");
    check(inetd_quota_valid(1, 1), "single-session quota 1+1 accepted");
    check(inetd_quota_valid(2, 2), "quota 2+2 accepted");
    check(inetd_quota_valid(1, 3), "quota 1+3 accepted");
    check(!inetd_quota_valid(0, 1), "zero sessions rejected");
    check(!inetd_quota_valid(3, 1), "three sessions unsupported");
    check(!inetd_quota_valid(2, 3), "quota sum > 4 rejected");
    check(!inetd_quota_valid(1, 4), "reserve > 3 rejected");

    /* Baseline admits one session. */
    s = base();
    check(refuse(&s) == 0, "idle default snapshot admits");

    /* Sessions cap and quota inconsistency. */
    s = base();
    s.sessions = 2;
    check(is_refused(&s, "sessions"), "max_sessions caps refusal");
    s = base();
    s.reserve_sockets = 3;
    check(is_refused(&s, "quota"), "snapshot quota inconsistency refuses");

    /* Socket reservation boundary: used + reserve <= max. */
    s = base();
    s.sockets_max = 4;
    s.sockets_used = 3;
    s.reserve_sockets = 1;
    check(refuse(&s) == 0, "sockets 3+1=4 admitted");
    s.sockets_used = 4;
    check(is_refused(&s, "sockets"), "sockets 4+1>4 refused");
    s.reserve_sockets = 0;
    check(refuse(&s) == 0, "sockets 4+0=4 admitted");

    /* kstat and bank boundaries. */
    s = base();
    s.banks_ok = 0;
    check(is_refused(&s, "kstat"), "missing kstat refuses");
    s = base();
    s.banks_free = 0;
    s.banks_lazy = 0;
    check(is_refused(&s, "banks"), "no free/lazy bank refuses");
    s.banks_lazy = 1;
    check(refuse(&s) == 0, "one lazy bank admits");

    /* FD boundary: a session needs 3 fds; closing the listener refunds 1
     * at the session cap. */
    s = base();
    s.fds_used = 5;                     /* free 3, need 3 */
    check(refuse(&s) == 0, "fds free=need admitted");
    s.fds_used = 6;                     /* free 2, need 3 */
    check(is_refused(&s, "fds"), "fds free=need-1 refused");
    s = base();
    s.sessions = 1;
    s.fds_used = 6;                     /* at cap: need 2, free 2 */
    check(refuse(&s) == 0, "fds at cap with listener refund admitted");
    s.fds_used = 7;                     /* free 1, need 2 */
    check(is_refused(&s, "fds"), "fds at cap free=need-1 refused");

    /* OFT reserve boundary (HTTP listener+conn+file reserve = 3). */
    s = base();
    s.oft_used = 10;                    /* free 6, need 3 + reserve 3 */
    check(refuse(&s) == 0, "oft free=need+reserve admitted");
    s.oft_used = 11;                    /* free 5, need 3 + 3 */
    check(is_refused(&s, "oft"), "oft free=need+reserve-1 refused");
    s = base();
    s.sessions = 1;                     /* at cap: need 2 + reserve 3 */
    s.oft_used = 11;                    /* free 5 */
    check(refuse(&s) == 0, "oft at cap free=need+reserve admitted");
    s.oft_used = 12;                    /* free 4 */
    check(is_refused(&s, "oft"), "oft at cap free=need+reserve-1 refused");
    /* Pipe reserve boundary: two session pipes + pipeline reserve 2. */
    s = base();
    s.pipes_used = 6;                   /* free 2, reserve 0 */
    check(refuse(&s) == 0, "pipes free=2 admitted");
    s.pipes_used = 7;                   /* free 1 */
    check(is_refused(&s, "pipes"), "pipes free=1 refused");
    s = base();
    s.reserve_pipes = 2;                /* pipeline reserve */
    s.pipes_used = 4;                   /* free 4, need 2 + 2 */
    check(refuse(&s) == 0, "pipes free=2+reserve admitted");
    s.pipes_used = 5;                   /* free 3 */
    check(is_refused(&s, "pipes"), "pipes free=2+reserve-1 refused");

    /* PTY boundary: real free count for telnet, ignored for raw services. */
    s = base();
    s.ptys_free = 1;
    check(refuse(&s) == 0, "one free PTY admits telnet");
    s.ptys_free = 0;
    check(is_refused(&s, "ptys"), "zero free PTYs refuses telnet");
    s.ptys_free = 255;
    check(refuse(&s) == 0, "unknown PTY count (255) admits");
    s = base();
    s.telnet = 0;
    s.ptys_free = 0;
    check(refuse(&s) == 0, "non-telnet service does not consume a PTY");

    if (fails)
        printf("inetd_capacity-host-test: %d FAILURES\n", fails);
    else
        printf("inetd_capacity-host-test: ALL PASS\n");
    return fails != 0;
}

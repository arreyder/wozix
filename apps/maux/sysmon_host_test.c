/* Host unit test for apps/maux/sysmon_common.h (M6 workstation UX).
 * Pure ISO C under test -- no maux headers, no stubs needed.
 *
 * Build & run from the repo root:
 *   cc -std=c99 -Wall -Wextra -Werror -o /tmp/sysmon_host_test \
 *     apps/maux/sysmon_host_test.c && /tmp/sysmon_host_test
 */
#include <stdio.h>
#include <string.h>

#include "sysmon_common.h"

static int failures;

static void check(int cond, const char *what)
{
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++failures;
    }
}

int main(void)
{
    char bar[64], up[16], msg[512];
    int r, c, t;

    /* Bar math: 0/50/100, overflow clamping, negative clamping. */
    sysmon_bar(0, 20, bar);
    check(!strcmp(bar, "--------------------"), "bar 0%");
    sysmon_bar(50, 20, bar);
    check(!strcmp(bar, "##########----------"), "bar 50%");
    sysmon_bar(100, 20, bar);
    check(!strcmp(bar, "####################"), "bar 100%");
    sysmon_bar(250, 20, bar);
    check(!strcmp(bar, "####################"), "bar overflow clamps");
    sysmon_bar(-5, 20, bar);
    check(!strcmp(bar, "--------------------"), "bar negative clamps");
    sysmon_bar(33, 10, bar);
    check(!strcmp(bar, "###-------"), "bar partial width");

    /* Burn-in box: every shifted frame over 2 h stays strictly inside 80x24. */
    for (t = 0; t <= 7200; t += 7) {
        sysmon_shift((unsigned long)t, SYSMON_HEIGHT, SYSMON_WIDTH, &r, &c);
        if (r < 0 || c < 0 || r + SYSMON_HEIGHT > 24 || c + SYSMON_WIDTH > 80) {
            check(0, "burn-in box");
            break;
        }
    }
    check(t > 7200, "burn-in box holds 0..7200 s");
    /* Steps actually move (no stuck offset). */
    {
        int r0, c0, r1, c1, moved = 0;
        sysmon_shift(0, SYSMON_HEIGHT, SYSMON_WIDTH, &r0, &c0);
        for (t = 10; t <= 300; t += 10) {
            sysmon_shift((unsigned long)t, SYSMON_HEIGHT, SYSMON_WIDTH, &r1, &c1);
            if (r1 != r0 || c1 != c0)
                moved = 1;
        }
        check(moved, "burn-in offset moves");
    }
    /* Degenerate geometry cannot divide by zero. */
    sysmon_shift(12345, 99, 200, &r, &c);
    check(r >= 0 && r + 24 <= 24 && c >= 0 && c + 80 <= 80, "burn-in clamps geometry");

    /* Uptime formatting. */
    sysmon_uptime(0, up, sizeof up);
    check(!strcmp(up, "0:00:00"), "uptime zero");
    sysmon_uptime(60UL * 3723UL, up, sizeof up); /* 1:02:03 */
    check(!strcmp(up, "1:02:03"), "uptime 1:02:03");
    sysmon_uptime(60UL * 90061UL, up, sizeof up); /* 25:01:01 */
    check(!strcmp(up, "25:01:01"), "uptime >24 h");

    /* motd summary formatting. */
    motd_summary(msg, sizeof msg, "Wozix workstation (patched kernel)",
        8, 5, 1, 60UL * 3723UL, 1);
    check(strstr(msg, "Wozix workstation (patched kernel)\n") == msg, "motd os line");
    check(strstr(msg, "RamWorks: 5/8 banks free (320 KiB of 512 KiB)\n") != NULL,
        "motd memory line");
    check(strstr(msg, "up 1:02:03 | try: vidmode 80 | sysmon | dmesg | pkg list\n") != NULL,
        "motd uptime+hint line");
    motd_summary(msg, sizeof msg, "Wozix workstation", 0, 0, 0, 0, 0);
    check(strstr(msg, "RamWorks: unknown (no SYS_KSTAT)\n") != NULL, "motd no-kstat line");
    check(strstr(msg, "up ? | try:") != NULL, "motd unknown uptime");

    if (failures)
        printf("sysmon-host-test: %d FAILURES\n", failures);
    else
        printf("sysmon-host-test: ALL PASS\n");
    return failures != 0;
}

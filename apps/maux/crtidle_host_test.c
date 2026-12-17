/* crtidle host unit test (A2-1494).
 *
 * Drives the exact core the guest builds (crtidle_core.h):
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I apps/maux \
 *       apps/maux/crtidle_host_test.c -o build/crtidle_host_test
 *
 * Covers CRTBLANK_TIMEOUT parsing (default 300, 0 disables, invalid
 * falls back to the default, huge values clamp), the /etc/rc.conf
 * byte scanner (line-start key only, first assignment wins, CR and
 * high-bit guest text, EOF-terminated value), the local-console gate
 * (console device bytes $80-$83 only; serial $85 and PTY $86-$8D are
 * bypassed, as are pipes/files/sockets), and the idle deadline
 * (expiry, poll budget, tick wrap, disabled-is-never-due).  Exit 0 iff
 * every check passes.
 */
#include <stdio.h>
#include <string.h>

#include "crtidle_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        ++fails;
    }
}

static void test_parse(void)
{
    unsigned long v = 999;

    check(ci_parse_timeout(NULL, &v) == 0 && v == 300, "NULL -> default 300");
    check(ci_parse_timeout("", &v) == 0 && v == 300, "empty -> default 300");
    check(ci_parse_timeout("0", &v) == 1 && v == 0, "0 disables");
    check(ci_parse_timeout("2", &v) == 1 && v == 2, "2 (sim override)");
    check(ci_parse_timeout("300", &v) == 1 && v == 300, "300");
    check(ci_parse_timeout("0007", &v) == 1 && v == 7, "leading zeros");
    check(ci_parse_timeout("86400", &v) == 1 && v == 86400, "one day");
    check(ci_parse_timeout("86401", &v) == 1 && v == 86400, "over a day clamps");
    check(ci_parse_timeout("99999999999999999999", &v) == 1 && v == 86400,
          "huge value clamps, no overflow");
    check(ci_parse_timeout("-5", &v) == 0 && v == 300, "negative -> default");
    check(ci_parse_timeout("abc", &v) == 0 && v == 300, "junk -> default");
    check(ci_parse_timeout("12x", &v) == 0 && v == 300, "trailing junk -> default");
    check(ci_parse_timeout(" 5", &v) == 0 && v == 300, "leading space -> default");
    check(ci_parse_timeout("+5", &v) == 0 && v == 300, "plus sign -> default");
}

static int scan(const char *text, unsigned long *out)
{
    struct ci_scan s;
    const unsigned char *p = (const unsigned char *)text;

    ci_scan_init(&s);
    while (*p)
        ci_scan_feed(&s, (char)*p++);
    ci_scan_finish(&s);
    return ci_scan_timeout(&s, out);
}

static void test_scan(void)
{
    unsigned long v = 0;
    int found;

    found = scan("VIDMODE=80\nCRTBLANK_TIMEOUT=300\nENABLE_DMESG=YES\n", &v);
    check(found && v == 300, "rc.conf: finds 300");
    found = scan("CRTBLANK_TIMEOUT=2\n", &v);
    check(found && v == 2, "rc.conf: finds sim override 2");
    found = scan("CRTBLANK_TIMEOUT=0\n", &v);
    check(found && v == 0, "rc.conf: 0 disables");
    found = scan("VIDMODE=80\nENABLE_DMESG=YES\n", &v);
    check(!found && v == 300, "rc.conf: missing key -> default");
    found = scan("# CRTBLANK_TIMEOUT=9\nCRTBLANK_TIMEOUT=42\n", &v);
    check(found && v == 42, "rc.conf: comment line does not match");
    found = scan("XCRTBLANK_TIMEOUT=9\n", &v);
    check(!found && v == 300, "rc.conf: prefixed key does not match");
    found = scan("CRTBLANK_TIMEOUT=42\nCRTBLANK_TIMEOUT=9\n", &v);
    check(found && v == 42, "rc.conf: first assignment wins");
    found = scan("CRTBLANK_TIMEOUT=abc\n", &v);
    check(!found && v == 300, "rc.conf: invalid value -> default");
    found = scan("CRTBLANK_TIMEOUT=\n", &v);
    check(!found && v == 300, "rc.conf: empty value -> default");
    found = scan("CRTBLANK_TIMEOUT=99999\n", &v);
    check(found && v == 86400, "rc.conf: huge value clamps");
    found = scan("A=1\nCRTBLANK_TIMEOUT=17", &v);
    check(found && v == 17, "rc.conf: EOF-terminated value counts");
    found = scan("CRTBLANK_TIMEOUT=5 # seconds\n", &v);
    check(found && v == 5, "rc.conf: inline comment ends the value");
    {
        /* Raw maux text: high bit set, CR line endings. */
        char raw[64];
        const char *plain = "VIDMODE=80\rCRTBLANK_TIMEOUT=23\r";
        unsigned i;
        for (i = 0; plain[i]; ++i)
            raw[i] = (char)((unsigned char)plain[i] | 0x80);
        raw[i] = 0;
        found = scan(raw, &v);
        check(found && v == 23, "rc.conf: high-bit CR text still scans");
    }
}

static void test_kind(void)
{
    check(ci_is_local_console(0x80) && ci_is_local_console(0x81) &&
          ci_is_local_console(0x82) && ci_is_local_console(0x83),
          "console device bytes $80-$83 are local");
    check(!ci_is_local_console(0x84), "$84 /dev/null is not local");
    check(!ci_is_local_console(0x85), "$85 SSC serial is not local");
    check(!ci_is_local_console(0x86) && !ci_is_local_console(0x89) &&
          !ci_is_local_console(0x8A) && !ci_is_local_console(0x8D),
          "PTY master/slave bytes are not local");
    check(!ci_is_local_console(1) && !ci_is_local_console(2) &&
          !ci_is_local_console(3) && !ci_is_local_console(6) &&
          !ci_is_local_console(-1) && !ci_is_local_console(0),
          "pipe/file/socket/closed are not local");
}

static void test_deadline(void)
{
    unsigned long base = 100000UL;   /* ticks */

    check(!ci_expired(300, base, base), "not due at the prompt");
    check(!ci_expired(300, base, base + 300UL * 60UL - 1UL), "not due 1 tick early");
    check(ci_expired(300, base, base + 300UL * 60UL), "due exactly at deadline");
    check(ci_expired(2, base, base + 120UL), "due after 2 s");
    check(!ci_expired(0, base, base + 86400UL * 60UL * 4UL), "0 never due");
    check(ci_poll_ms(300, base, base) == 300000, "poll budget is the full timeout");
    check(ci_poll_ms(300, base, base + 60UL) == 299000, "poll budget ticks down");
    check(ci_poll_ms(300, base, base + 300UL * 60UL) == 0, "poll budget 0 when due");
    check(ci_poll_ms(0, base, base) == -1, "disabled: no poll budget");
    /* Tick wrap: activity just before the 32-bit wrap, now just after. */
    check(ci_deadline(2, base) == base + 120UL, "absolute deadline");
    check(ci_deadline(300, 0xFFFFFFF0UL) == ((0xFFFFFFF0UL + 18000UL) & 0xFFFFFFFFUL),
          "absolute deadline wraps masked to 32 bits");
    check(ci_expired(2, 0xFFFFFFF0UL, 200UL), "deadline survives tick wrap");
    check(!ci_expired(300, 0xFFFFFFF0UL, 200UL), "long timeout not due across wrap");
}

static void test_should_blank(void)
{
    unsigned long base = 5000UL, now = base + 2UL * 60UL;

    check(ci_should_blank(2, 0x80, base, now), "local console + expired -> blank");
    check(!ci_should_blank(2, 0x85, base, now), "SSC serial bypasses");
    check(!ci_should_blank(2, 0x8A, base, now), "PTY slave bypasses");
    check(!ci_should_blank(2, 0x86, base, now), "PTY master bypasses");
    check(!ci_should_blank(2, 1, base, now), "pipe bypasses");
    check(!ci_should_blank(0, 0x80, base, now), "disabled never blanks");
    check(!ci_should_blank(300, 0x80, base, now), "not yet idle enough");
}

static void test_prompt(void)
{
    check(ci_tail_is_prompt("abc msh$ ", 9, "msh$ "), "tail ends with prompt");
    check(ci_tail_is_prompt("msh$ ", 5, "msh$ "), "whole tail is prompt");
    check(ci_tail_is_prompt("xmsh$ ", 6, "msh$ "), "prompt after other output");
    check(!ci_tail_is_prompt("msh$ abc", 8, "msh$ "), "echoed partial line is no prompt");
    check(!ci_tail_is_prompt("hi", 2, "msh$ "), "tail shorter than prompt");
    check(!ci_tail_is_prompt("msh$ ", 5, ""), "empty prompt never matches");
    check(!ci_tail_is_prompt(NULL, 5, "msh$ "), "NULL tail");
    check(!ci_tail_is_prompt("msh$ ", 5, NULL), "NULL prompt");
}

int main(void)
{
    test_prompt();
    test_parse();
    test_scan();
    test_kind();
    test_deadline();
    test_should_blank();
    printf("crtidle_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

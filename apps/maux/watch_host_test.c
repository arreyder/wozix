/* watch_host_test.c -- watch_core.h on the host (A2-1070). */
#include <stdio.h>
#include <string.h>

#include "watch_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static int is(const char *s, unsigned long want)
{
    unsigned long us = 0;

    return wt_interval(s, &us) == 0 && us == want;
}

static int bad(const char *s)
{
    unsigned long us = 0;

    return wt_interval(s, &us) == -1;
}

int main(void)
{
    CHECK(is("2", 2000000UL), "2 s");
    CHECK(is("0.5", 500000UL), "0.5 s");
    CHECK(is(".5", 500000UL), ".5 s");
    CHECK(is("0.1", 100000UL), "0.1 s");
    CHECK(is("1.0", 1000000UL), "1.0 s");
    CHECK(is("10.7", 10700000UL), "10.7 s");
    CHECK(is("3600", 3600000000UL), "3600 s (the cap)");

    CHECK(bad(""), "empty");
    CHECK(bad("0"), "0");
    CHECK(bad("0.0"), "0.0");
    CHECK(bad("3600.5"), "3600.5 (over the cap)");
    CHECK(bad("3601"), "3601 (over the cap)");
    CHECK(bad("1.25"), "1.25 (two fractional digits)");
    CHECK(bad("1."), "1. (no fractional digit)");
    CHECK(bad("-1"), "-1");
    CHECK(bad("1x"), "1x");
    CHECK(bad("x"), "x");
    CHECK(bad("99999999999"), "a huge number");

    /* A2-1616: shell-wrap detection. */
    CHECK(!wt_needs_shell("ls"), "plain command execs directly");
    CHECK(!wt_needs_shell("echo hello world"), "spaces alone do not wrap");
    CHECK(!wt_needs_shell(""), "an empty argument does not wrap");
    CHECK(!wt_needs_shell("/bin/ls"), "a path does not wrap");
    CHECK(!wt_needs_shell("a_b-c.d"), "word punctuation does not wrap");
    CHECK(!wt_needs_shell("grep #foo file"), "# is literal in a word");
    CHECK(!wt_needs_shell("echo hi!"), "! is literal in a word");
    CHECK(wt_needs_shell("a|b"), "pipe");
    CHECK(wt_needs_shell("a;b"), "semicolon");
    CHECK(wt_needs_shell("a&&b"), "and-and");
    CHECK(wt_needs_shell("a||b"), "or-or");
    CHECK(wt_needs_shell("a&b"), "background");
    CHECK(wt_needs_shell("a>b"), "redirect out");
    CHECK(wt_needs_shell("a<b"), "redirect in");
    CHECK(wt_needs_shell("$VAR"), "variable");
    CHECK(wt_needs_shell("a`b`"), "backquotes");
    CHECK(wt_needs_shell("a(b)c"), "subshell");
    CHECK(wt_needs_shell("{a,b}"), "braces");
    CHECK(wt_needs_shell("a*b"), "glob star");
    CHECK(wt_needs_shell("a?b"), "glob question");
    CHECK(wt_needs_shell("a[0-9]b"), "glob class");
    CHECK(wt_needs_shell("~/x"), "tilde");
    CHECK(wt_needs_shell("a\"b"), "double quote");
    CHECK(wt_needs_shell("a'b"), "single quote");
    CHECK(wt_needs_shell("a\\b"), "backslash");
    CHECK(wt_needs_shell("a\nb"), "newline");

    {
        char *plain[] = { "ls", "-l", "/tmp" };
        char *pipe[] = { "ls", "|", "wc", "-l" };
        char joined[WT_CMD_MAX];

        CHECK(!wt_needs_shell_argv(plain, 3), "plain argv execs directly");
        CHECK(wt_needs_shell_argv(pipe, 4), "one metacharacter wraps the argv");
        CHECK(wt_join(joined, sizeof joined, plain, 3) == 0 &&
              strcmp(joined, "ls -l /tmp") == 0,
              "join keeps argument order and single spaces");
        CHECK(wt_join(joined, sizeof joined, pipe, 4) == 0 &&
              strcmp(joined, "ls | wc -l") == 0,
              "join rebuilds a pipeline line");
        CHECK(wt_join(joined, sizeof joined, pipe, 1) == 0 &&
              strcmp(joined, "ls") == 0,
              "join of one argument is itself");
        CHECK(wt_join(joined, 8, plain, 3) == -1,
              "join refuses a too-long line instead of truncating");
        CHECK(wt_join(joined, 1, pipe, 1) == -1, "join needs room for the NUL");
    }

    printf("watch_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

/* Host unit tests for the A2-1546 cli_help.h contract (pure C; no SDK).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux cli_help_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "cli_help.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

/* Build argv[0] plus n words and ask cli_help for the answer. */
static int ask(int reserved, int n, const char *const *words)
{
    char *argv[8];
    int i;

    argv[0] = (char *)"tool";
    for (i = 0; i < n && i < 7; i++)
        argv[i + 1] = (char *)words[i];
    return cli_help(n + 1, argv, reserved);
}

static const char *one[] = {"-h"};
static const char *help[] = {"--help"};
static const char *s_h[] = {"-s", "-h"};
static const char *h_file[] = {"-h", "file"};
static const char *file_h[] = {"file", "-h"};
static const char *dash_h[] = {"--", "-h"};
static const char *dash[] = {"-"};
static const char *x[] = {"-x"};
static const char *sxh[] = {"-s", "-x", "-h"};
static const char *hangup[] = {"--hangup"};
static const char *help1[] = {"-help"};
static const char *nocase[] = {"-H"};
static const char *s_value[] = {"-s", "sep", "-h"};

int main(void)
{
    check(ask(0, 0, (const char *const *)0) == 0, "no arguments is not help");
    check(ask(0, 1, one) == 1, "-h is help");
    check(ask(0, 1, help) == 1, "--help is help");
    check(ask(0, 2, s_h) == 1, "-h after another option is help");
    check(ask(0, 2, h_file) == 1, "-h before an operand is help");
    check(ask(0, 2, file_h) == 0, "an operand ends the scan (file -h)");
    check(ask(0, 2, dash_h) == 0, "-- ends the scan");
    check(ask(0, 1, dash) == 0, "a lone - is an operand, not help");
    check(ask(0, 1, x) == 0, "an unknown option is not help");
    check(ask(0, 3, sxh) == 1, "-h is found among several options");
    check(ask(0, 1, hangup) == 0, "--hangup is not --help");
    check(ask(0, 1, help1) == 0, "-help is not --help");
    check(ask(0, 1, nocase) == 0, "-H is not -h");
    check(ask(0, 3, s_value) == 0,
          "an option value ending the option run stops the scan");

    check(ask(1, 1, one) == 0, "reserved -h is never help");
    check(ask(1, 1, help) == 1, "reserved tools still answer --help");
    check(ask(1, 2, s_h) == 0, "reserved -h after another option");
    check(ask(1, 3, sxh) == 0, "reserved -h among several options");

    printf("cli_help: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

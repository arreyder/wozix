/* pgrep_host_test.c -- pgrep_core.h on the host (A2-1070). */
#include <stdio.h>
#include <string.h>

#include "pgrep_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

int main(void)
{
    char n[PG_NAME_MAX];

    pg_name("/bin/msh", n, sizeof n);
    CHECK(!strcmp(n, "msh"), "name of /bin/msh is %s", n);
    pg_name("sleep 5", n, sizeof n);
    CHECK(!strcmp(n, "sleep"), "name of 'sleep 5' is %s", n);
    pg_name("(netd)", n, sizeof n);
    CHECK(!strcmp(n, "(netd)"), "name of (netd) is %s", n);
    pg_name("", n, sizeof n);
    CHECK(!n[0], "empty command line has an empty name");
    pg_name("/", n, sizeof n);
    CHECK(!strcmp(n, ""), "a bare / has no name (got %s)", n);

    CHECK(pg_match("msh", "msh", 0) && pg_match("msh", "sh", 0) &&
          pg_match("aXbXc", "Xb", 0) && pg_match("abc", "abc", 0),
          "substring matches");
    CHECK(!pg_match("abc", "abcd", 0) && !pg_match("msh", "", 0) &&
          !pg_match("", "m", 0), "substring refusals");
    CHECK(pg_match("msh", "msh", 1) && !pg_match("msh", "sh", 1) &&
          !pg_match("msh", "msh ", 1), "exact matches");

    CHECK(pg_sig("TERM") == 15 && pg_sig("SIGTERM") == 15 && pg_sig("9") == 9 &&
          pg_sig("0") == 0 && pg_sig("KILL") == 9 && pg_sig("HUP") == 1 &&
          pg_sig("USR1") == 10 && pg_sig("SIGKILL") == 9,
          "signal names and numbers");
    CHECK(pg_sig("16") < 0 && pg_sig("") < 0 && pg_sig("SIG") < 0 &&
          pg_sig("TERMX") < 0 && pg_sig("1x") < 0 && pg_sig("-1") < 0,
          "signal refusals");

    printf("pgrep_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

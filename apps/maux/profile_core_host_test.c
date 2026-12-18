/* profile_core_host_test.c -- host test for profile_core.h (A2-1814).
 *
 * Build:  cc -std=gnu99 -O2 -Wall -Wextra -iquote apps/maux \
 *             -o profile_core_host_test apps/maux/profile_core_host_test.c
 * Run:    profile_core_host_test [real-profile-path]
 *
 * With the path argument the real etc/profile is parsed too: its only
 * exported key must be PS1 and the value must be exactly "a2e0$ ".
 * Exit 0 = all checks pass.
 */
#include <stdio.h>
#include <string.h>

#include "profile_core.h"

static int checks, fails;

static void check(int ok, const char *what)
{
    ++checks;
    if (!ok) {
        ++fails;
        printf("FAIL %s\n", what);
    }
}

static void want(const char *line, const char *wk, const char *wv)
{
    char k[64], v[192];
    int r = pf_parse_line(line, (int)strlen(line), k, sizeof k, v, sizeof v);
    char msg[256];

    snprintf(msg, sizeof msg, "assign [%s] -> %s", line, wk ? wk : "(none)");
    if (wk) {
        check(r == 1 && !strcmp(k, wk) && !strcmp(v, wv), msg);
    } else {
        check(r == 0, msg);
    }
}

int main(int argc, char **argv)
{
    char k[64], v[192];

    /* the shape /etc/profile uses */
    want("PS1=\"a2e0$ \"", "PS1", "a2e0$ ");
    want("PS1='a2e0$ '", "PS1", "a2e0$ ");
    want("  PS1 = \"a2e0$ \"  ", "PS1", "a2e0$ ");
    want("export PS1=\"a2e0$ \"", "PS1", "a2e0$ ");
    /* quotes protect '#' and '='; trailing text after the close is ignored */
    want("PS1=\"a2e0$ \" # the console prompt", "PS1", "a2e0$ ");
    want("QUOTED=\"a=b # c\"", "QUOTED", "a=b # c");
    /* unquoted: trimmed, ' #' starts a comment, '=' is content */
    want("TZ=UTC   ", "TZ", "UTC");
    want("FOO=bar # c", "FOO", "bar");
    want("A=B=C", "A", "B=C");
    want("PATH=/bin:/usr/bin", "PATH", "/bin:/usr/bin");
    /* empty value, CRLF line ends */
    want("EMPTY=", "EMPTY", "");
    want("FOO=bar\r", "FOO", "bar");
    want("PS1=\"a2e0$ \"\r", "PS1", "a2e0$ ");
    /* not assignments */
    want("", 0, 0);
    want("   \t  ", 0, 0);
    want("# PS1=a2e0$", 0, 0);
    want("  # comment", 0, 0);
    want("PS1=", "PS1", "");
    want("PS1 =", "PS1", "");
    want("=oops", 0, 0);
    want("exportPS1=x", "exportPS1", "x");
    want("export 1x=y", 0, 0);
    want("exportPS1=x=y", "exportPS1", "x=y");
    /* truncation never overflows the caller's buffers */
    {
        char big[300], kk[8], vv[16];

        memset(big, 'a', sizeof big);
        memcpy(big, "ABCDEFGHIJ=", 11);
        {
            int r = pf_parse_line(big, (int)sizeof big, kk, sizeof kk,
                                  vv, sizeof vv);
            check(r == 1 && strlen(kk) == 7 && strlen(vv) == 15,
                  "overlong key/value truncate to the buffers");
        }
    }
    /* the real file: PS1="a2e0$ " is the only assignment */
    if (argc > 1) {
        FILE *f = fopen(argv[1], "r");
        char line[512];
        int ps1 = 0, others = 0;

        if (!f) {
            check(0, "etc/profile opens");
        } else {
            while (fgets(line, sizeof line, f)) {
                int n = (int)strlen(line);

                while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
                    line[--n] = 0;
                if (pf_parse_line(line, n, k, sizeof k, v, sizeof v)) {
                    if (!strcmp(k, "PS1")) {
                        ++ps1;
                        check(!strcmp(v, "a2e0$ "),
                              "etc/profile PS1 is exactly 'a2e0$ '");
                    } else {
                        ++others;
                    }
                }
            }
            fclose(f);
            check(ps1 == 1, "etc/profile sets PS1 exactly once");
            check(others == 0, "etc/profile carries no other assignment");
        }
    }
    printf("profile_core_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

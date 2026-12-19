/* Host test for the /etc/passwd + /etc/group parsers (A2-705).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I sdk/maux/common \
 *       -o /tmp/pwd_host_test pwd_host_test.c pwd_parse.c && /tmp/pwd_host_test
 *
 * Exit 0 iff every check passes. No MAME, no emulator, no real /etc reads:
 * the parsers run over in-memory text exactly as pwd.c/grp.c feed them.
 */
#include <stdio.h>
#include <string.h>

#include "pwd_internal.h"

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

static const char passwd_text[] =
    "# sample passwd\n"
    "\n"
    "root:x:0:0:Super User:/root:/bin/msh\n"
    "bin:x:1:1:System Binaries:/bin:/bin/false\n"
    "user:x:1000:100:Apple User:/home/user:/bin/msh\n"
    "nocolonfields\n"
    "baduid:x:abc:100:Bad:/none:/bin/null\n"
    "short:x:5\n"
    "longnameexceedingtwentyfourchars:x:7:7:G:/very/long/home/directory/path/that/goes/on/and/on:/bin/sh\n";

static const char group_text[] =
    "# sample group\n"
    "root:x:0:\n"
    "wheel:x:10:user,bin\n"
    "user:x:100:\n"
    "dev:x:1000:user,root,bin,extra1,extra2,extra3,extra4,extra5,extra6\n";

int main(void)
{
    struct maux_pwd_fields pf;
    struct maux_grp_fields gf;
    int off, n;
    int plen = (int)strlen(passwd_text);
    int glen = (int)strlen(group_text);

    check(maux_pwd_find_name(passwd_text, plen, "user", &pf) == 0 &&
          pf.uid == 1000 && pf.gid == 100 &&
          strcmp(pf.dir, "/home/user") == 0 &&
          strcmp(pf.shell, "/bin/msh") == 0,
          "pwd find user by name");
    check(maux_pwd_find_uid(passwd_text, plen, 1, &pf) == 0 &&
          strcmp(pf.name, "bin") == 0, "pwd find bin by uid");
    check(maux_pwd_find_name(passwd_text, plen, "us", &pf) != 0,
          "pwd prefix is not a match");
    check(maux_pwd_find_name(passwd_text, plen, "nosuch", &pf) != 0,
          "pwd unknown name misses");
    check(maux_pwd_find_name(passwd_text, plen, "baduid", &pf) != 0,
          "pwd malformed uid line is skipped");
    check(maux_pwd_find_name(passwd_text, plen, "short", &pf) != 0,
          "pwd short line (no gid) is skipped");
    check(maux_pwd_find_name(passwd_text, plen, "nocolonfields", &pf) != 0,
          "pwd colonless line is skipped");

    /* Over-long name truncates to 23 chars + NUL, still findable by uid. */
    check(maux_pwd_find_uid(passwd_text, plen, 7, &pf) == 0 &&
          strlen(pf.name) == 23 && pf.uid == 7,
          "pwd long name truncates safely");
    check(maux_pwd_find_uid(passwd_text, plen, 9999, &pf) != 0,
          "pwd unknown uid misses");

    off = 0;
    n = 0;
    while (maux_pwd_next(passwd_text, plen, &off, &pf) == 0)
        n++;
    check(n == 4, "pwd iteration yields the 4 valid entries (root bin user long)");

    check(maux_grp_find_name(group_text, glen, "wheel", &gf) == 0 &&
          gf.gid == 10 && strcmp(gf.members, "user,bin") == 0,
          "grp find wheel with members");
    check(maux_grp_find_gid(group_text, glen, 100, &gf) == 0 &&
          strcmp(gf.name, "user") == 0, "grp find user by gid");
    check(maux_grp_find_name(group_text, glen, "root", &gf) == 0 &&
          gf.gid == 0 && gf.members[0] == '\0',
          "grp empty member list");
    check(maux_grp_find_gid(group_text, glen, 555, &gf) != 0,
          "grp unknown gid misses");

    off = 0;
    n = 0;
    while (maux_grp_next(group_text, glen, &off, &gf) == 0)
        n++;
    check(n == 4, "grp iteration yields 4 entries");

    /* Single-line parse edge cases. */
    {
        const char *line = "u:x:65535:65535:G:/:/bin/sh";
        check(maux_pwd_parse_line(line, line + strlen(line), &pf) == 0 &&
              pf.uid == 65535, "pwd max id parses");
    }
    {
        const char *line = "u:x:65536:0:G:/:/bin/sh";
        check(maux_pwd_parse_line(line, line + strlen(line), &pf) != 0,
              "pwd id overflow rejected");
    }
    {
        const char *line = "u:x:70000:100:G:/:/bin/sh";
        check(maux_pwd_parse_line(line, line + strlen(line), &pf) != 0,
              "pwd id 70000 rejected (no 16-bit wrap)");
    }
    {
        const char *line = ":x:0:0:G:/:/bin/sh";
        check(maux_pwd_parse_line(line, line + strlen(line), &pf) != 0,
              "pwd empty name rejected");
    }
    {
        const char *line = "#comment:x:0:0:G:/:/bin/sh";
        check(maux_pwd_parse_line(line, line + strlen(line), &pf) != 0,
              "pwd comment line rejected");
    }
    {
        const char *line = "u:x:0:0";
        check(maux_pwd_parse_line(line, line + strlen(line), &pf) == 0 &&
              pf.gecos[0] == '\0' && pf.dir[0] == '\0' && pf.shell[0] == '\0',
              "pwd trailing fields default empty");
    }

    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}

/* doas_host_test.c -- doas_core.h on the host (A2-1070). */
#include <stdio.h>
#include <string.h>

#include "doas_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static int parsed(const char *line, struct doas_rule *r)
{
    return doas_parse(line, r) == 0;
}

int main(void)
{
    static const char *wheel[] = { "wheel", 0 };
    static const char *none[] = { 0 };
    struct doas_rule r, a, b, two[2];

    CHECK(parsed("permit :wheel", &r) && r.action == 1 && r.is_group &&
          !strcmp(r.subject, "wheel") && !r.target[0] && !r.cmd[0],
          "permit :wheel");
    CHECK(parsed("permit nopass alice as root cmd /bin/ls", &r) &&
          r.action == 1 && !r.is_group && r.nopass && !strcmp(r.subject, "alice") &&
          !strcmp(r.target, "root") && !strcmp(r.cmd, "/bin/ls"),
          "permit nopass alice as root cmd /bin/ls");
    CHECK(parsed("deny bob", &r) && r.action == 0 && !r.nopass &&
          !strcmp(r.subject, "bob"), "deny bob");
    CHECK(parsed("  permit\t:wheel  # trailing comment", &r) && r.is_group,
          "tabs and comments");
    CHECK(doas_parse("# comment", &r) == 1 && doas_parse("", &r) == 1 &&
          doas_parse("   \t", &r) == 1, "comments and blanks are skipped");

    CHECK(doas_parse("allow bob", &r) == -1, "an unknown action");
    CHECK(doas_parse("permit", &r) == -1, "a missing subject");
    CHECK(doas_parse("permit bob as", &r) == -1, "a missing target");
    CHECK(doas_parse("permit bob foo", &r) == -1, "an unknown clause");
    CHECK(doas_parse("deny nopass bob", &r) == -1, "nopass on deny");
    CHECK(doas_parse("permit nopass", &r) == -1, "nopass without a subject");
    CHECK(doas_parse("permit averyveryverylongusernamethatisover24", &r) == -1,
          "an over-long subject");
    CHECK(doas_parse("permit bob as root cmd", &r) == -1, "cmd without a path");
    CHECK(doas_parse("permit :", &r) == -1, "an empty group");

    CHECK(parsed("permit :wheel", &a) && doas_match(&a, "apple", wheel, 1, "root", "/bin/ls"),
          ":wheel matches a wheel member");
    CHECK(!doas_match(&a, "apple", none, 0, "root", "/bin/ls"),
          ":wheel does not match a non-member");
    CHECK(!doas_match(&a, "bob", none, 0, "root", "/bin/ls"),
          ":wheel does not match a non-member");

    CHECK(parsed("permit nopass alice as root cmd ls", &b) &&
          doas_match(&b, "alice", none, 0, "root", "/bin/ls") &&
          doas_match(&b, "alice", none, 0, "root", "ls") &&
          !doas_match(&b, "alice", none, 0, "root", "/bin/cat") &&
          !doas_match(&b, "alice", none, 0, "bin", "/bin/ls") &&
          !doas_match(&b, "bob", none, 0, "root", "/bin/ls"),
          "as/cmd restrictions");

    CHECK(parsed("deny bob", &two[0]) && parsed("permit bob", &two[1]) &&
          doas_first(two, 2, "bob", none, 0, "root", "/bin/ls") == 0,
          "the first match wins (deny)");
    CHECK(parsed("permit bob", &two[0]) && parsed("deny bob", &two[1]) &&
          doas_first(two, 2, "bob", none, 0, "root", "/bin/ls") == 0 &&
          two[0].action == 1,
          "the first match wins (permit)");
    CHECK(doas_first(two, 2, "carol", none, 0, "root", "/bin/ls") == -1,
          "no match denies");

    printf("doas_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

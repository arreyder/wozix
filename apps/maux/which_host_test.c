/* which_host_test.c -- which_core.h on the host (A2-1070). */
#include <stdio.h>
#include <string.h>

#include "which_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static int next_is(const char *path, unsigned *pos, const char *want)
{
    char dir[WC_PATH_MAX];

    return wc_next(path, pos, dir, sizeof dir) && !strcmp(dir, want);
}

int main(void)
{
    char dir[WC_PATH_MAX], out[WC_PATH_MAX];
    unsigned pos = 0;

    CHECK(next_is("/bin:/usr/bin", &pos, "/bin"), "first dir");
    CHECK(next_is("/bin:/usr/bin", &pos, "/usr/bin"), "second dir");
    CHECK(!wc_next("/bin:/usr/bin", &pos, dir, sizeof dir), "end of list");

    pos = 0;
    CHECK(next_is(":/bin:", &pos, ""), "leading empty entry is the cwd");
    CHECK(next_is(":/bin:", &pos, "/bin"), "then /bin");
    CHECK(next_is(":/bin:", &pos, ""), "then a trailing empty entry");
    CHECK(!wc_next(":/bin:", &pos, dir, sizeof dir), "and the end");

    pos = 0;
    CHECK(next_is("a:", &pos, "a"), "a: -> a");
    CHECK(next_is("a:", &pos, ""), "a: -> then the cwd");
    CHECK(!wc_next("a:", &pos, dir, sizeof dir), "a: -> then the end");

    pos = 0;
    CHECK(!wc_next("", &pos, dir, sizeof dir), "an empty PATH has no entries");

    CHECK(wc_join("/bin", "ls", out, sizeof out) == 0 && !strcmp(out, "/bin/ls"),
          "join /bin + ls = %s", out);
    CHECK(wc_join("", "ls", out, sizeof out) == 0 && !strcmp(out, "ls"),
          "join cwd + ls = %s", out);
    CHECK(wc_join("/", "ls", out, sizeof out) == 0 && !strcmp(out, "/ls"),
          "join / + ls = %s", out);
    CHECK(wc_join("/bin/", "ls", out, sizeof out) == 0 && !strcmp(out, "/bin/ls"),
          "join /bin/ + ls = %s", out);
    CHECK(wc_join("/bin", "ls", out, 4) == -1, "a too-small buffer is refused");
    CHECK(wc_join("", "abcdef", out, 4) == -1, "a too-long name is refused");

    printf("which_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

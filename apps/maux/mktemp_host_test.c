/* Host unit tests for the A2-655 mktemp core (pure C; no SDK). The create
 * step is a stubbed function pointer, so the collision retry loop is driven
 * exactly.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux mktemp_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "mktemp_core.h"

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

/* Stub: fail the first `fail_first` calls, then succeed; record what it saw. */
struct stub {
    int fail_first;
    int calls;
    char seen[64][MK_MAX_PATH];
};

static int stub_create(void *ctx, const char *path)
{
    struct stub *s = (struct stub *)ctx;
    s->calls++;
    if (s->calls <= s->fail_first)
        return 1;                       /* "already exists" */
    snprintf(s->seen[0], MK_MAX_PATH, "%s", path);
    return 0;
}

static void test_expand(void)
{
    char b[MK_MAX_PATH];
    int n;

    n = mk_expand(MK_DEFAULT_TMPL, "ABC123", b, sizeof b);
    check(n == 15 && strcmp(b, "/tmp/tmp.ABC123") == 0, "the default template expands");
    check(n == (int)strlen(b), "the returned length is the stored length");

    n = mk_expand("xXXXXXXyXXXXXXz", "ABC123", b, sizeof b);
    check(n == 15 && strcmp(b, "xXXXXXXyABC123z") == 0, "only the LAST X run is replaced");

    n = mk_expand("aXXXXXb", "ABC123", b, sizeof b);
    check(n == -1 && b[0] == '\0', "a run of fewer than six X is rejected");

    n = mk_expand("aXXXXXXXX", "ABC123", b, sizeof b);
    check(n == 9 && strcmp(b, "aABC123AB") == 0, "a longer run cycles the name");

    n = mk_expand("noXhere", "ABC123", b, sizeof b);
    check(n == -1, "a template with no X run is rejected");

    b[0] = 'q';
    n = mk_expand(MK_DEFAULT_TMPL, "ABC123", b, 8);
    check(n == -1 && b[0] == '\0', "a template that does not fit is a failure, not a truncation");
}

static void test_name(void)
{
    char a[MK_NAME_LEN + 1], b[MK_NAME_LEN + 1], c[MK_NAME_LEN + 1];
    int i;

    mk_name(a, 12345UL, 0UL);
    mk_name(b, 12345UL, 0UL);
    check(strlen(a) == MK_NAME_LEN, "the name is six characters");
    check(strcmp(a, b) == 0, "the name is deterministic for a seed and salt");
    mk_name(c, 12345UL, 1UL);
    check(strcmp(a, c) != 0, "a different salt gives a different name");
    for (i = 0; i < MK_NAME_LEN; i++) {
        const char *p = strchr(MK_ALPHABET, a[i]);
        check(p != NULL, "the name uses only the alphabet");
    }
    mk_name(c, 99999UL, 7UL);
    check(strcmp(a, c) != 0, "a different seed gives a different name");
}

static void test_try(void)
{
    struct stub s;
    char out[MK_MAX_PATH];
    char expect[MK_MAX_PATH];
    char want[MK_NAME_LEN + 1];

    memset(&s, 0, sizeof s);
    s.fail_first = 3;
    check(mk_try(stub_create, &s, MK_DEFAULT_TMPL, 4242UL, 10, out, sizeof out) == 1,
          "a collision is retried and the fourth candidate succeeds");
    check(s.calls == 4, "exactly four creates were attempted");
    mk_name(want, 4242UL, 3UL);
    mk_expand(MK_DEFAULT_TMPL, want, expect, sizeof expect);
    check(strcmp(out, expect) == 0, "the created path is the succeeding candidate");

    memset(&s, 0, sizeof s);
    s.fail_first = 999;
    check(mk_try(stub_create, &s, MK_DEFAULT_TMPL, 4242UL, 5, out, sizeof out) == 0,
          "an always-colliding name gives up");
    check(s.calls == 5, "it stops at the attempt bound, not forever");
    check(out[0] == '\0', "the path is cleared when nothing could be created");

    memset(&s, 0, sizeof s);
    check(mk_try(stub_create, &s, MK_DEFAULT_TMPL, 1UL, 0, out, sizeof out) == 0,
          "a zero attempt bound fails immediately");
    check(s.calls == 0, "and attempts nothing");

    memset(&s, 0, sizeof s);
    check(mk_try(stub_create, &s, "aXXXXXb", 1UL, 5, out, sizeof out) == 0,
          "an invalid template cannot create anything");
    check(s.calls == 0, "an invalid template is caught before the first create");
}

int main(void)
{
    test_expand();
    test_name();
    test_try();
    printf("mktemp_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

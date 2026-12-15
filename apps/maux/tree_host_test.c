/* tree_host_test.c -- tree_core.h on the host (A2-1070). */
#include <stdio.h>
#include <string.h>

#include "tree_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static int is(const unsigned char *anc, int depth, int last, const char *want)
{
    char out[TR_MAX_DEPTH * 4 + 8];

    return tr_prefix(out, sizeof out, anc, depth, last) == 0 &&
           !strcmp(out, want);
}

int main(void)
{
    unsigned char a[TR_MAX_DEPTH];
    char small[4];

    memset(a, 0, sizeof a);
    CHECK(is(a, 1, 1, "`-- "), "depth 1, last");
    CHECK(is(a, 1, 0, "|-- "), "depth 1, not last");

    memset(a, 0, sizeof a);
    a[0] = 0;
    CHECK(is(a, 2, 1, "|   `-- "), "depth 2 under a not-last ancestor");
    a[0] = 1;
    CHECK(is(a, 2, 0, "    |-- "), "depth 2 under a last ancestor");

    a[0] = 0;
    a[1] = 1;
    CHECK(is(a, 3, 0, "|       |-- "), "depth 3, mixed ancestors");

    CHECK(tr_prefix(small, sizeof small, a, 1, 0) == -1, "a small buffer is refused");
    CHECK(tr_prefix(small, sizeof small, a, 0, 0) == -1, "depth 0 is refused");

    printf("tree_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

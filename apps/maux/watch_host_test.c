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

    printf("watch_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

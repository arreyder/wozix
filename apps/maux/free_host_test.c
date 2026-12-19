/* free_host_test.c -- free's user-visible labels (A2-1616). */
#include <stdio.h>
#include <string.h>

#include "free_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static int has(const char *s, const char *sub)
{
    return strstr(s, sub) != 0;
}

int main(void)
{
    const char *l = FREE_MAINRAM_LINE;
    unsigned n = (unsigned)strlen(l);

    CHECK(has(l, "MainRAM:"), "the line still names MainRAM");
    CHECK(has(l, "64 KiB fixed"), "the line still names the fixed 64 KiB");
    CHECK(has(l, "kernel flat"), "direct boot Wozix is a flat kernel");
    CHECK(has(l, "VFS/drivers"), "the runtime half is VFS/drivers");
    CHECK(has(l, "video/io"), "the fixed hardware half keeps video/io");
    CHECK(!has(l, "ProDOS"), "no stale ProDOS MLI runtime label");
    CHECK(n > 0 && l[n - 1] == '\n', "the line is newline-terminated");

    printf("free_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

/* offload host unit test (A2-1645).
 *
 * Drives the SDK helper (sdk/maux/common/offload.c) on the host:
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
 *       -I sdk/maux/include sdk/maux/common/test/offload_host_test.c \
 *       sdk/maux/common/offload.c -o build/offload_host_test
 *
 * Covers unset, each disabling value, each non-disabling value, and the
 * combinations.  Exit 0 iff every check passes.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <offload.h>

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        ++fails;
        printf("FAIL: %s\n", what);
    }
}

static void clear_env(void)
{
    unsetenv("WOZIX_NO_OFFLOAD");
    unsetenv("WOZIX_OFFLOAD");
}

static void check_env(const char *no, const char *en, int want, const char *what)
{
    clear_env();
    if (no)
        setenv("WOZIX_NO_OFFLOAD", no, 1);
    if (en)
        setenv("WOZIX_OFFLOAD", en, 1);
    check(maux_offload_enabled() == want, what);
    clear_env();
}

int main(void)
{
    clear_env();
    check(maux_offload_enabled() == 1, "unset -> enabled");
    check_env("1", NULL, 0, "WOZIX_NO_OFFLOAD=1 -> disabled");
    check_env("0", NULL, 1, "WOZIX_NO_OFFLOAD=0 -> enabled");
    check_env(NULL, "0", 0, "WOZIX_OFFLOAD=0 -> disabled");
    check_env(NULL, "1", 1, "WOZIX_OFFLOAD=1 -> enabled");
    check_env("1", "1", 0, "NO_OFFLOAD=1 + OFFLOAD=1 -> disabled");
    check_env("0", "0", 0, "NO_OFFLOAD=0 + OFFLOAD=0 -> disabled");
    check_env("0", "1", 1, "NO_OFFLOAD=0 + OFFLOAD=1 -> enabled");
    check_env("", NULL, 1, "empty WOZIX_NO_OFFLOAD -> enabled");
    check_env(NULL, "", 1, "empty WOZIX_OFFLOAD -> enabled");
    check_env("2", NULL, 1, "WOZIX_NO_OFFLOAD=2 is not '1' -> enabled");
    check_env(NULL, "2", 1, "WOZIX_OFFLOAD=2 is not '0' -> enabled");
    check_env("true", NULL, 1, "WOZIX_NO_OFFLOAD=true is not '1' -> enabled");
    check_env("1 ", NULL, 1, "trailing space is not exact -> enabled");

    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}

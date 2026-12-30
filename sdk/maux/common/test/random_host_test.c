/* Host fallback oracle for maux_random_bytes/maux_random_seed (A2-1397).
 *
 * The card half of random.c is #ifdef __clang__ and absent here, so this
 * exercises exactly the no-CoGS path: a software mixer seeded from
 * SYS_TICK, the pid and a call counter. It must always return success,
 * fill every byte, and not repeat itself between calls (even with a frozen
 * tick, which is what the counter is for).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include \
 *       random.c random_host_test.c -o random_host_test
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <kstat.h>
#include <maux.h>

int _errno;

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond)
        printf("ok: %s\n", what);
    else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

/* Frozen tick: two calls must still differ (the counter), and a seed must
 * be usable. */
int maux_tick(struct maux_tickinfo *t)
{
    t->ticks = 0x123456UL;
    return 0;
}

int main(void)
{
    unsigned char a[16], b[16];
    unsigned long s1, s2;
    int i, nonzero = 0;

    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    check(maux_random_bytes(a, sizeof a) == 0, "sw: fill returns success");
    for (i = 0; i < (int)sizeof a; i++)
        nonzero |= a[i];
    check(nonzero != 0, "sw: the mixer fills real bytes");
    check(maux_random_bytes(b, sizeof b) == 0 &&
          memcmp(a, b, sizeof a) != 0,
          "sw: consecutive calls differ even with a frozen tick");
    check(maux_random_bytes(a, 0) == 0, "sw: a zero-length fill is a no-op");
    check(maux_random_bytes(0, 4) == -1 && errno == EINVAL,
          "sw: a NULL buffer is EINVAL");
    s1 = maux_random_seed();
    s2 = maux_random_seed();
    check(s1 != 0 && s1 != s2, "sw: seeds are nonzero and differ");

    printf("random_host_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

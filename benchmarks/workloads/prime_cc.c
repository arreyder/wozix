/* prime_cc.c -- deterministic compute workload for comparing cc65 vs LLVM-MOS
 * builds produced by a2cc and profiled under MAME 0.285 (a2test profile-build).
 * Counts primes <= 500 via trial division + computes a deterministic checksum. */
#include <stdio.h>

static unsigned is_prime(unsigned n)
{
    unsigned d;
    if (n < 2)
        return 0;
    if ((n & 1) == 0)
        return n == 2;
    for (d = 3; d * d <= n; d += 2) {
        if (n % d == 0)
            return 0;
    }
    return 1;
}

int main(void)
{
    unsigned n, count = 0;
    unsigned long sum = 0;
    for (n = 2; n <= 500; ++n) {
        if (is_prime(n)) {
            ++count;
            sum += n;
        }
    }
    printf("primes=%u sum=%lu\n", count, sum);
    return 0;
}

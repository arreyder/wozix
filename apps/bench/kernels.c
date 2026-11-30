#include <string.h>
#include "kernels.h"

#ifndef __CC65__
/* Page-aligned on every target so indexed accesses cross pages identically
 * (cc65 builds get them from asm/benchbuf.s: cc65 C cannot align). */
__attribute__((aligned(256))) uint8_t bench_src[BENCH_BUF_LEN];
__attribute__((aligned(256))) uint8_t bench_dst[BENCH_BUF_LEN];
#endif
volatile uint16_t bench_seed = 1;
const char bench_str[] = "Hello, Apple IIe! 65C02 at 1.023 MHz";

uint16_t sum16(const uint8_t *p, uint16_t n)
{
    uint16_t s1 = 0, s2 = 0;
    while (n--) {
        s1 = (uint16_t)(s1 + *p++);
        s2 = (uint16_t)(s2 + s1);
    }
    return (uint16_t)(s1 ^ s2);
}

/* x = x*25173 + 13849; d = 3i+1; acc = (acc + x/d) ^ (x%d) */
uint16_t k_arith_c(void)
{
    uint16_t x = bench_seed, acc = 0;
    uint8_t i;
    for (i = 1; i <= ARITH_ITERS; i++) {
        uint16_t d = (uint16_t)(3u * i + 1u);
        x = (uint16_t)(x * 25173u + 13849u);
        acc = (uint16_t)((uint16_t)(acc + x / d) ^ (x % d));
    }
    return acc;
}

uint16_t k_sieve_c(void)
{
    uint16_t i, j, count = 0;
    uint8_t *f = bench_dst;
    memset(f, 1, SIEVE_N);
    f[0] = f[1] = 0;
    for (i = 2; i * i < SIEVE_N; i++)
        if (f[i])
            for (j = i * i; j < SIEVE_N; j += i)
                f[j] = 0;
    for (i = 0; i < SIEVE_N; i++)
        count += f[i];
    return count;
}

/* Copy bench_str into bench_dst, reverse it in place, toggle ASCII letter
 * case, then return len + sum((i+1) * c) mod 2^16. */
uint16_t k_str_c(void)
{
    char *s = (char *)bench_dst;
    uint8_t len, i, j;
    uint16_t sum;
    strcpy(s, bench_str);
    len = (uint8_t)strlen(s);
    for (i = 0, j = (uint8_t)(len - 1); i < j; i++, j--) {
        char t = s[i];
        s[i] = s[j];
        s[j] = t;
    }
    for (i = 0; i < len; i++) {
        char c = s[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
            s[i] = (char)(c ^ 0x20);
    }
    sum = len;
    for (i = 0; i < len; i++)
        sum = (uint16_t)(sum + (uint16_t)(i + 1) * (uint8_t)s[i]);
    return sum;
}

/* src[i] = 7i+3 (mod 256); dst = src; sum16(dst) */
uint16_t k_copy_c(void)
{
    uint16_t i;
    for (i = 0; i < BENCH_BUF_LEN; i++)
        bench_src[i] = (uint8_t)(i * 7u + 3u);
    memcpy(bench_dst, bench_src, BENCH_BUF_LEN);
    return sum16(bench_dst, BENCH_BUF_LEN);
}

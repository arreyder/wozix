/* Portable benchmark kernels shared by cc65, LLVM-MOS, the host oracle and
 * (semantically) the handwritten 65C02 versions in asm/kernels65.s.
 *
 * Every kernel is argument-free and returns a 16-bit checksum so the same
 * calling convention works for cc65 (fastcall, A/X return) and LLVM-MOS
 * (A/X return) without per-compiler glue. All arithmetic is explicitly
 * 8/16-bit unsigned so the host oracle (gcc, 64-bit) computes identical
 * values.
 */
#ifndef A2LAB_KERNELS_H
#define A2LAB_KERNELS_H

#include <stdint.h>

#define BENCH_BUF_LEN   1024u
#define SIEVE_N         512u   /* primes below 512: 97 */
#define SIEVE_EXPECT    97u
#define ARITH_ITERS     64u

extern uint8_t bench_src[BENCH_BUF_LEN];
extern uint8_t bench_dst[BENCH_BUF_LEN];
extern const char bench_str[];        /* NUL-terminated, < 64 chars */
/* Opaque seed (=1). volatile so whole-program optimizers (LLVM-MOS LTO)
 * cannot constant-fold k_arith into a literal. */
extern volatile uint16_t bench_seed;

/* C implementations */
uint16_t k_arith_c(void);  /* LCG + 16-bit mul/div/mod */
uint16_t k_sieve_c(void);  /* returns prime count below SIEVE_N */
uint16_t k_str_c(void);    /* copy, reverse, case-toggle, weighted sum */
uint16_t k_copy_c(void);   /* fill, memcpy 1 KiB, sum16 */

/* Handwritten 65C02 implementations (cc65 builds only) */
uint16_t k_arith_asm(void);
uint16_t k_sieve_asm(void);
uint16_t k_str_asm(void);
uint16_t k_copy_asm(void);

/* Shared helper: s1 += b; s2 += s1 (both mod 2^16); return s1 ^ s2.
 * (An 8-bit Fletcher is degenerate here: each 256-byte page of the 7i+3
 * fill is a permutation of 0..255, so both 8-bit sums are always zero.) */
uint16_t sum16(const uint8_t *p, uint16_t n);

#endif

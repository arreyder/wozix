/* SHA-256 compression variants for the cycle benchmark (apps/bench/sha).
 * All take the 8-word state and one 64-byte block, FIPS 180-4. */
#ifndef SHA256K_H
#define SHA256K_H
#include <stdint.h>
void sha_ref(uint32_t h[8], const uint8_t *blk);   /* sbase libutil/sha256.c, verbatim */
void sha_opt(uint32_t h[8], const uint8_t *blk);   /* rewritten for 6502 compilers */
#endif

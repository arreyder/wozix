/* crc32_core.h -- pure core for /bin/crc32 (A2-1679).
 *
 * The standard IEEE CRC-32 (reflected polynomial 0xEDB88320, init and
 * final xor 0xFFFFFFFF) -- the exact algorithm the A2FPGA streaming
 * reducer's A2F_RDC_OP_CRC32 and the SDK's a2f_sdk_sw_crc32 implement.
 *
 * The offload path streams fixed RAM windows through the reducer's
 * CRC_SEED register (A2-1683): the running state is the pre-final-xor
 * value, seeded 0xFFFFFFFF and carried as `previous_out ^ 0xFFFFFFFF`
 * (see crc32_sw_update/crc32_sw_final).  zlib's crc32_combine() (GF(2)
 * matrix exponentiation) remains here as the host-test reference for the
 * old per-window join and as a fallback oracle.
 *
 * No allocation, no I/O: the guest tool (apps/maux/crc32.c) and the host
 * test (firmware/wpu-fpga/test/crc32_core_host_test.c) share this header.
 */
#ifndef CRC32_CORE_H
#define CRC32_CORE_H

#include <stdint.h>

/* One table entry per byte, generated once (no big .rodata table). */
static inline uint32_t crc32_poly_byte(uint8_t b)
{
    uint32_t c = b;
    int k;
    for (k = 0; k < 8; k++) {
        c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : (c >> 1);
    }
    return c;
}

/* CRC-32 of [p, p+n) from a running value `crc` (pre-final-xor form). */
static inline uint32_t crc32_sw_update(uint32_t crc, const uint8_t *p, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; i++) {
        crc = (crc >> 8) ^ crc32_poly_byte((uint8_t)((crc ^ p[i]) & 0xFFu));
    }
    return crc;
}

/* CRC-32 of [p, p+n), final form. */
static inline uint32_t crc32_sw(const uint8_t *p, uint32_t n)
{
    return crc32_sw_update(0xFFFFFFFFu, p, n) ^ 0xFFFFFFFFu;
}

/* Final CRC from a pre-final-xor running state (the reducer's CRC_SEED
 * register holds exactly this state). */
static inline uint32_t crc32_sw_final(uint32_t state)
{
    return state ^ 0xFFFFFFFFu;
}

/* Adler-32 (RFC 1950): A starts at 1, B at 0; the state is A | B<<16.
 * This is the reducer's A2F_RDC_OP_ADLER32 / LANE_ADLER32 (A2-1688). */
static inline uint32_t adler32_sw_update(uint32_t state, const uint8_t *p,
                                         uint32_t n)
{
    uint32_t a = state & 0xFFFFu;
    uint32_t b = (state >> 16) & 0xFFFFu;
    uint32_t i;
    for (i = 0u; i < n; i++) {
        a = (a + (uint32_t)p[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return a | (b << 16);
}

static inline uint32_t adler32_sw(const uint8_t *p, uint32_t n)
{
    return adler32_sw_update(1u, p, n);
}

/* GF(2) matrix times vector. */
static inline uint32_t crc32_gf2_times(const uint32_t *mat, uint32_t vec)
{
    uint32_t sum = 0u;
    int n = 0;
    while (vec != 0u) {
        if (vec & 1u) {
            sum ^= mat[n];
        }
        vec >>= 1;
        n++;
    }
    return sum;
}

static inline void crc32_gf2_square(uint32_t *square, const uint32_t *mat)
{
    int n;
    for (n = 0; n < 32; n++) {
        square[n] = crc32_gf2_times(mat, mat[n]);
    }
}

/* zlib crc32_combine(): crc(A||B) from crc(A), crc(B) and len(B).  Both
 * inputs are final CRC values (after the 0xFFFFFFFF xor). */
static inline uint32_t crc32_combine(uint32_t crc1, uint32_t crc2, uint32_t len2)
{
    uint32_t even[32], odd[32];
    uint32_t row;
    int n;

    if (len2 == 0u) {
        return crc1;
    }
    odd[0] = 0xEDB88320u;
    row = 1u;
    for (n = 1; n < 32; n++) {
        odd[n] = row;
        row <<= 1;
    }
    crc32_gf2_square(even, odd);   /* even = one zero bit  */
    crc32_gf2_square(odd, even);   /* odd  = two zero bits */
    do {
        crc32_gf2_square(even, odd);
        if (len2 & 1u) {
            crc1 = crc32_gf2_times(even, crc1);
        }
        len2 >>= 1;
        if (len2 == 0u) {
            break;
        }
        crc32_gf2_square(odd, even);
        if (len2 & 1u) {
            crc1 = crc32_gf2_times(odd, crc1);
        }
        len2 >>= 1;
    } while (len2 != 0u);
    return crc1 ^ crc2;
}

#endif /* CRC32_CORE_H */

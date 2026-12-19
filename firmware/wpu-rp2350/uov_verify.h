/* A2-1654 (GitHub #15): compact UOV post-quantum signature verification
 * for the RP2350 WPU. GF(2^8) with AES polynomial 0x11B, parameterized
 * UOV-Ip/classic profile (q=256, v vinegar vars, o oil vars, n=v+o,
 * m=o equations). Production code is verify-only, zero-malloc; keygen
 * and signing live only in the HOST test helper.
 *
 * Public key layout (per equation k=0..m-1, in order):
 *   upper-triangular quadratic coefficients c[i][j] for i=0..n-1,
 *   j=i..n-1 (row-major over i), then n linear coefficients, then the
 *   constant term. pk_len = m * (n*(n+1)/2 + n + 1).
 * Signature: n GF(256) elements. Digest: m GF(256) elements; the
 * message form is SHA-256(msg)[0..m) (uov_digest).
 * Verify: P_k(sig) == digest[k] for all k, constant-time compare.
 */
#ifndef UOV_VERIFY_H
#define UOV_VERIFY_H

#include <stdint.h>
#include <stddef.h>

#define UOV_GF_POLY 0x11B
#define UOV_MAX_V 32
#define UOV_MAX_O 32
#define UOV_MAX_N 64

typedef struct {
    uint8_t v; /* vinegar variables */
    uint8_t o; /* oil variables = equations m */
} uov_params_t;

#define UOV_N(p) ((unsigned)(p)->v + (unsigned)(p)->o)
#define UOV_M(p) ((unsigned)(p)->o)

/* The compact profile proven by the HOST test vectors. */
#define UOV_PROFILE_V 12
#define UOV_PROFILE_O 8

int uov_params_valid(const uov_params_t *p);
size_t uov_pk_len(const uov_params_t *p);
size_t uov_sig_len(const uov_params_t *p);
size_t uov_digest_len(const uov_params_t *p);

/* Branchless GF(256) arithmetic (0x11B). gf_inv(0)==0 by convention. */
uint8_t gf_mul(uint8_t a, uint8_t b);
uint8_t gf_inv(uint8_t a);
uint8_t gf_div(uint8_t a, uint8_t b);

/* SHA-256(msg)[0..m) into out (m <= 32). Returns 0 ok, -1 bad args. */
int uov_digest(const uint8_t *msg, size_t len, uint8_t *out, size_t m);

/* 1 valid, 0 invalid signature/digest, -1 malformed (NULL, bad params,
 * or a length not exactly the parameterized size). No OOB access on
 * malformed input: lengths are checked before any buffer is read. */
int uov_verify(const uov_params_t *p, const uint8_t *pk, size_t pk_len,
               const uint8_t *sig, size_t sig_len,
               const uint8_t *digest, size_t digest_len);
int uov_verify_msg(const uov_params_t *p, const uint8_t *pk, size_t pk_len,
                   const uint8_t *sig, size_t sig_len,
                   const uint8_t *msg, size_t msg_len);

#endif

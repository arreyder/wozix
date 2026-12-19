/* A2-1654: streaming WPU service session for UOV verification.
 * Guest protocol (over the existing $C0nX MMIO window, ops additive):
 *   1. Write A0=v, B0=o; CTRL START|WPU_OP_UOV_BEGIN (8). STATUS.ERR
 *      set means the parameter set does not fit the staging buffers.
 *   2. FEED writes stream pk bytes, then signature bytes, then digest
 *      bytes, in that fixed order, exactly uov_pk_len+sig_len+
 *      digest_len contiguous bytes (no framing/checksum added).
 *   3. CTRL START|WPU_OP_UOV_FINAL (9): R0..R3 = 1 valid, 0 invalid,
 *      0xFFFFFFFF malformed/incomplete (STATUS.ERR also set).
 * Ops 0..6 (mul/divmod/CRC) are unchanged; FEED only diverts to this
 * session between BEGIN and FINAL. Zero-malloc; staging is static. */
#ifndef WPU_UOV_SVC_H
#define WPU_UOV_SVC_H

#include <stdint.h>
#include <stddef.h>
#include "uov_verify.h"

#define WPU_UOV_SVC_MAX_PK 2048
#define WPU_UOV_SVC_MAX_SIG 64
#define WPU_UOV_SVC_MAX_DIGEST 32

typedef struct {
    uov_params_t params;
    uint8_t pk[WPU_UOV_SVC_MAX_PK];
    uint8_t sig[WPU_UOV_SVC_MAX_SIG];
    uint8_t digest[WPU_UOV_SVC_MAX_DIGEST];
    size_t pk_len, sig_len, digest_len; /* expected sizes for params */
    size_t fed;                         /* bytes fed so far */
    uint8_t active;                     /* between BEGIN and FINAL */
    uint8_t overflow;                   /* latched overfeed */
} wpu_uov_svc_t;

void wpu_uov_svc_reset(wpu_uov_svc_t *s);
int  wpu_uov_svc_begin(wpu_uov_svc_t *s, unsigned v, unsigned o);
int  wpu_uov_svc_feed(wpu_uov_svc_t *s, uint8_t byte); /* 0 ok, -1 dropped */
int  wpu_uov_svc_final(wpu_uov_svc_t *s); /* 1 valid, 0 invalid, -1 malformed */

#endif

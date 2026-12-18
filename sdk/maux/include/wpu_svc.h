/* A2-1653 / P1-COPROC-OFFLOAD-3: shared WPU streaming-offload services
 * on top of A2-1650's wpu.h dispatch. Auto-detection via SYS_KSTAT
 * (MAUX_CAP_WPU / MAUX_CAP_COGS bits and slot classes), global
 * maux_offload_enabled() env override, and bit-identical 65C02
 * software fallback on every path. 0 kernel bytes.
 *
 * Services:
 *  - POSIX cksum streaming (MSB-first CRC + octet-count fold). The
 *    WPU window's CRC32-POSIX-INIT engine (firmware op 6) takes over
 *    from the first >=16-byte chunk of a stream; shorter first
 *    chunks and absent WPU run the identical software core.
 *  - SHA-256: streaming software core, plus a CoGS HASH ($30)
 *    one-shot shortcut for whole inputs that fit the owned-service
 *    frame when a CoGS proves itself and offload is enabled. The
 *    WPU window has no SHA engine (A2-1650 scope), so CoGS-or-
 *    software is the honest dispatch.
 *  - PackBits RLE streaming encode/decode (software core; no HW op
 *    exists in the A2-1650 window yet -- the API is the seam). */
#ifndef _MAUX_WPU_SVC_H
#define _MAUX_WPU_SVC_H

#include <stddef.h>
#include <stdint.h>

int maux_wpu_svc_wpu(void);    /* env ok AND SYS_KSTAT proves the WPU */
int maux_wpu_svc_cogs(void);   /* env ok AND SYS_KSTAT proves a CoGS */

/* --- POSIX cksum ------------------------------------------------- */
typedef struct {
    uint32_t crc;        /* running MSB-first register (SW path) */
    uint32_t len_lo;     /* octet count, low word */
    uint32_t len_hi;     /* octet count, high word */
    uint8_t  on_device;  /* stream lives in the WPU POSIX engine */
    uint8_t  started;    /* any update seen yet */
} wpu_cksum_ctx;

void wpu_cksum_init(wpu_cksum_ctx *ctx);
void wpu_cksum_update(wpu_cksum_ctx *ctx, const uint8_t *buf, size_t len);
uint32_t wpu_cksum_finish(wpu_cksum_ctx *ctx);   /* complemented CRC */
uint32_t wpu_cksum_len_lo(const wpu_cksum_ctx *ctx);

/* One-shot convenience (software-identical). */
uint32_t wpu_cksum(const uint8_t *buf, size_t len);

/* --- SHA-256 ------------------------------------------------------ */
typedef struct {
    uint32_t h[8];
    uint32_t total_lo;   /* byte count (cc65 has no uint64_t) */
    uint32_t total_hi;
    uint8_t  block[64];
    unsigned used;
} wpu_sha256_ctx;

void wpu_sha256_init(wpu_sha256_ctx *ctx);
void wpu_sha256_update(wpu_sha256_ctx *ctx, const uint8_t *buf, size_t len);
void wpu_sha256_finish(wpu_sha256_ctx *ctx, uint8_t md[32]);
void wpu_sha256_sw(const uint8_t *buf, size_t len, uint8_t md[32]);

/* CoGS HASH one-shot when worthwhile (enabled + proven + fits the
 * owned-service frame); otherwise software. Returns 0 always on
 * success (md filled); the engine choice is internal. */
void wpu_sha256_oneshot(const uint8_t *buf, size_t len, uint8_t md[32]);

/* --- PackBits RLE ------------------------------------------------- */
typedef void (*wpu_emit_fn)(void *ud, uint8_t byte);

typedef struct {
    uint8_t  lit[128];
    uint8_t  litlen;
    wpu_emit_fn emit;
    void    *ud;
} wpu_rle_enc_ctx;

void wpu_rle_enc_init(wpu_rle_enc_ctx *ctx, wpu_emit_fn emit, void *ud);
void wpu_rle_enc_update(wpu_rle_enc_ctx *ctx, const uint8_t *buf, size_t len);
void wpu_rle_enc_finish(wpu_rle_enc_ctx *ctx);

typedef struct {
    int      left;       /* bytes left in current packet (>0 copy, <0 repeat) */
    uint8_t  valid;
    wpu_emit_fn emit;
    void    *ud;
} wpu_rle_dec_ctx;

void wpu_rle_dec_init(wpu_rle_dec_ctx *ctx, wpu_emit_fn emit, void *ud);
void wpu_rle_dec_update(wpu_rle_dec_ctx *ctx, const uint8_t *buf, size_t len);

#endif

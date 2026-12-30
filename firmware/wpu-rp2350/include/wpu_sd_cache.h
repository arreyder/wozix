/* wpu_sd_cache.h - Slice 1 Core-0 MicroSD versioned WPU module cache
 * (GH #104, A2-4134).
 *
 * Pure-C, allocation-free cache core for an 8.3-compatible FAT32
 * content-addressed layout:
 *
 *     /WPU/<MODID8>/<SHA8>.WPU
 *
 * MODID8 is the 8 uppercase ASCII hex digits of module_id (MSB first);
 * SHA8 is the 8 uppercase ASCII hex digits of sha256[0..3] (digest
 * byte 0 first).  Every path is exactly 26 characters plus NUL, so
 * Core-0 FatFs can use FF_USE_LFN=0 with zero LFN/Unicode overhead and
 * no path traversal surface.
 *
 * RT_LOAD_CACHED request frame (fixed little-endian, 40 bytes):
 *   +0  module_id        u32 LE
 *   +4  version          u32 LE  (wpu_mod_v1 format version, WPU_VERSION=1)
 *   +8  expected_sha256  [32]    (full SHA-256 digest, big-endian bytes)
 *
 * wpu_mod_v1 stores the format version as a u16 at header offset 4
 * (WPU_VERSION=1); the request carries it in a u32 and only the
 * matching value is accepted.  No cached bytes are trusted: a hit must
 * pass size bounds, full SHA-256, header module_id/version matching,
 * and the full existing wpu_verify() sandbox verifier.  The backends
 * and verifier are existing code: this header only adapts storage.
 *
 * On any error the cache zeroes the destination buffer and returns a
 * specific wpu_sd_status_t so callers fall back cleanly to $C090
 * streaming.  Storage callbacks return wpu_sd_status_t values as int:
 * is_present(): 1 if card present, 0 absent; read_file(): WPU_SD_OK
 * with *out_len set, WPU_SD_ERR_MISS if the path is absent,
 * WPU_SD_ERR_SIZE if the file exceeds cap, or another error for I/O;
 * optional write_file(): WPU_SD_OK on persisted, nonzero otherwise
 * (absent/read-only cards are ignored by the helper without touching
 * existing cached data).
 */
#ifndef WPU_SD_CACHE_H
#define WPU_SD_CACHE_H

#include <stddef.h>
#include <stdint.h>

#include "../../wpu-runtime/include/wpu_mod.h"

#ifdef __cplusplus
extern "C" {
#endif

/* /WPU/XXXXXXXX/XXXXXXXX.WPU = 26 chars + NUL. */
#define WPU_SD_PATH_MAX 32u
#define WPU_SD_PATH_CHARS 26u
#define WPU_SD_MANIFEST_PATH "/WPU/MANIFEST.TXT"

/* WPU_HEADER_LEN 48 + WPU_IMPORT_MAX 8 * 8 + WPU_CODE_MAX 4096 = 4208,
 * equal to WPU_RT_MAX_MODULE_BYTES. */
#define WPU_SD_MAX_IMAGE_BYTES 4208u
#define WPU_SD_REQUEST_BYTES 40u
#define WPU_SD_SHA256_BYTES 32u

typedef enum {
    WPU_SD_OK = 0,
    WPU_SD_ERR_NO_CARD = 1,
    WPU_SD_ERR_MISS = 2,
    WPU_SD_ERR_IO = 3,
    WPU_SD_ERR_SIZE = 4,
    WPU_SD_ERR_HASH = 5,
    WPU_SD_ERR_VERIFY = 6,
    WPU_SD_ERR_PARAM = 7
} wpu_sd_status_t;

typedef struct wpu_sd_rt_load_cached {
    uint32_t module_id;
    uint32_t version;
    uint8_t expected_sha256[WPU_SD_SHA256_BYTES];
} wpu_sd_rt_load_cached_t;

/* Convenience alias for callers that name the request rather than the
 * wire command. */
typedef wpu_sd_rt_load_cached_t wpu_sd_request_t;

/* Abstract storage backend: Core-0 SDIO/FatFs plugs in here later
 * without changing cache or verification logic. */
typedef struct wpu_sd_store_ops {
    void *ctx;
    int (*is_present)(void *ctx);
    int (*read_file)(void *ctx, const char *path, uint8_t *buf,
                     size_t cap, size_t *out_len);
    int (*write_file)(void *ctx, const char *path, const uint8_t *data,
                      size_t len); /* optional */
} wpu_sd_store_ops_t;

/* Format the canonical 8.3 path into path (needs WPU_SD_PATH_CHARS+1
 * bytes).  Returns WPU_SD_ERR_PARAM for NULL or short buffers. */
wpu_sd_status_t wpu_sd_format_path(uint32_t module_id,
                                   const uint8_t sha256[WPU_SD_SHA256_BYTES],
                                   char *path, size_t path_cap);

/* Strict validator: exactly /WPU/XXXXXXXX/XXXXXXXX.WPU, uppercase hex
 * only, bounded read (<= WPU_SD_PATH_MAX), no traversal. */
int wpu_sd_validate_path(const char *path);

/* Fixed little-endian RT_LOAD_CACHED frame codec.  encode returns 40
 * on success, 0 on NULL/param.  decode requires exactly 40 bytes and
 * returns WPU_SD_OK or WPU_SD_ERR_PARAM (truncated/malformed frames). */
size_t wpu_sd_encode_request(const wpu_sd_rt_load_cached_t *req,
                             uint8_t out[WPU_SD_REQUEST_BYTES]);
wpu_sd_status_t wpu_sd_decode_request(const uint8_t *in, size_t len,
                                      wpu_sd_rt_load_cached_t *out);

/* Cache hit path: is_present -> read_file -> size bound -> SHA-256
 * constant-time compare -> header module_id/version match ->
 * wpu_verify().  On success returns WPU_SD_OK and sets *out_len when
 * non-NULL.  On every error dst[0..dst_cap-1] is scrubbed and error
 * status is returned.  dst_cap may be smaller than the max image size;
 * a file larger than dst_cap returns WPU_SD_ERR_SIZE after scrub. */
wpu_sd_status_t wpu_sd_cache_load(const wpu_sd_store_ops_t *ops,
                                  const wpu_sd_rt_load_cached_t *req,
                                  uint8_t *dst, size_t dst_cap,
                                  size_t *out_len);

/* Decode a 40-byte RT_LOAD_CACHED frame then load as above.  Malformed
 * frames scrub dst and return WPU_SD_ERR_PARAM. */
wpu_sd_status_t wpu_sd_cache_load_frame(const wpu_sd_store_ops_t *ops,
                                        const uint8_t *frame, size_t frame_len,
                                        uint8_t *dst, size_t dst_cap,
                                        size_t *out_len);

/* Optional verified write-through: persists image at the canonical path
 * ONLY after full SHA-256 equals req->expected_sha256, header
 * module_id/version matches req, and wpu_verify() passes.  Returns
 * WPU_SD_OK on persisted, WPU_SD_ERR_NO_CARD if absent,
 * WPU_SD_ERR_IO if read-only/write fails/write_file NULL, or
 * HASH/VERIFY/SIZE/PARAM for invalid input.  Never alters a cached
 * file on validation failure. */
wpu_sd_status_t wpu_sd_cache_store(const wpu_sd_store_ops_t *ops,
                                   const wpu_sd_rt_load_cached_t *req,
                                   const uint8_t *image, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* WPU_SD_CACHE_H */

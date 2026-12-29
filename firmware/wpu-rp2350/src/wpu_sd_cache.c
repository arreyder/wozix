/* wpu_sd_cache.c - Slice 1 Core-0 MicroSD versioned WPU module cache
 * (GH #104, A2-4134).  Pure C11, allocation-free; reuses the existing
 * wpu_mod_v1 parser/verifier and the Slot-1 SHA-256 implementation. */
#include "wpu_sd_cache.h"

#include "wpu_a2pico2_slot1_fast.h"

#include <string.h>

_Static_assert(WPU_SD_MAX_IMAGE_BYTES == WPU_RT_MAX_MODULE_BYTES,
               "cache size bound must match wpu_mod_v1 max image bytes");

/* Weak verifier references mirror wpu_rt_fast.c: a build that does not
 * link the runtime verifier fails closed (WPU_SD_ERR_VERIFY) and can
 * never return a cache hit without the full sandbox verification. */
extern int wpu_verify(const uint8_t *mod, size_t len)
    __attribute__((weak));
extern int wpu_parse_header(const uint8_t *mod, size_t len,
                            wpu_header_t *hdr,
                            const uint8_t **code_out)
    __attribute__((weak));

static const char sd_hex_digits[] = "0123456789ABCDEF";

static void sd_wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint32_t sd_rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int sd_upper_hex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
}

wpu_sd_status_t wpu_sd_format_path(uint32_t module_id,
                                   const uint8_t sha256[WPU_SD_SHA256_BYTES],
                                   char *path, size_t path_cap)
{
    size_t i;

    if (sha256 == NULL || path == NULL || path_cap < WPU_SD_PATH_CHARS + 1u)
        return WPU_SD_ERR_PARAM;
    path[0] = '/';
    path[1] = 'W';
    path[2] = 'P';
    path[3] = 'U';
    path[4] = '/';
    for (i = 0; i < 8u; ++i) {
        unsigned shift = (unsigned)((7u - i) * 4u);
        path[5u + i] = sd_hex_digits[(module_id >> shift) & 0xfu];
    }
    path[13] = '/';
    for (i = 0; i < 4u; ++i) {
        uint8_t b = sha256[i];
        path[14u + i * 2u] = sd_hex_digits[b >> 4];
        path[15u + i * 2u] = sd_hex_digits[b & 0x0fu];
    }
    path[22] = '.';
    path[23] = 'W';
    path[24] = 'P';
    path[25] = 'U';
    path[26] = '\0';
    return WPU_SD_OK;
}

int wpu_sd_validate_path(const char *path)
{
    size_t i;
    char c;

    if (path == NULL)
        return 0;
    /* Bounded read: require the NUL within the fixed path size. */
    for (i = 0; i < WPU_SD_PATH_CHARS + 1u; ++i) {
        c = path[i];
        if (c == '\0')
            break;
    }
    if (i != WPU_SD_PATH_CHARS || path[WPU_SD_PATH_CHARS] != '\0')
        return 0;
    if (path[0] != '/' || path[1] != 'W' || path[2] != 'P' ||
        path[3] != 'U' || path[4] != '/')
        return 0;
    for (i = 5u; i < 13u; ++i)
        if (!sd_upper_hex(path[i]))
            return 0;
    if (path[13] != '/')
        return 0;
    for (i = 14u; i < 22u; ++i)
        if (!sd_upper_hex(path[i]))
            return 0;
    if (path[22] != '.' || path[23] != 'W' || path[24] != 'P' ||
        path[25] != 'U')
        return 0;
    return 1;
}

size_t wpu_sd_encode_request(const wpu_sd_rt_load_cached_t *req,
                             uint8_t out[WPU_SD_REQUEST_BYTES])
{
    if (req == NULL || out == NULL)
        return 0;
    sd_wr32le(out + 0, req->module_id);
    sd_wr32le(out + 4, req->version);
    memcpy(out + 8, req->expected_sha256, WPU_SD_SHA256_BYTES);
    return WPU_SD_REQUEST_BYTES;
}

wpu_sd_status_t wpu_sd_decode_request(const uint8_t *in, size_t len,
                                      wpu_sd_rt_load_cached_t *out)
{
    if (in == NULL || out == NULL || len != WPU_SD_REQUEST_BYTES)
        return WPU_SD_ERR_PARAM;
    out->module_id = sd_rd32le(in + 0);
    out->version = sd_rd32le(in + 4);
    memcpy(out->expected_sha256, in + 8, WPU_SD_SHA256_BYTES);
    return WPU_SD_OK;
}

/* Constant-time comparison of full 32-byte digests (no early exit). */
static int sd_digest_equal(const uint8_t a[WPU_SD_SHA256_BYTES],
                           const uint8_t b[WPU_SD_SHA256_BYTES])
{
    uint8_t diff = 0;
    size_t i;

    for (i = 0; i < WPU_SD_SHA256_BYTES; ++i)
        diff = (uint8_t)(diff | (uint8_t)(a[i] ^ b[i]));
    return diff == 0;
}

/* Security scrub: volatile stores defeat dead-store elimination even if
 * the caller never consumes dst again. */
static void sd_scrub(uint8_t *dst, size_t cap)
{
    volatile uint8_t *p = dst;
    size_t i;

    if (dst == NULL)
        return;
    for (i = 0; i < cap; ++i)
        p[i] = 0u;
}

static wpu_sd_status_t sd_verify_image(const uint8_t *image, size_t len,
                                       const wpu_sd_rt_load_cached_t *req)
{
    uint8_t digest[WPU_SD_SHA256_BYTES];
    wpu_header_t hdr;
    uint32_t mod_version;
    int rc;

    if (len < WPU_HEADER_LEN || len > WPU_SD_MAX_IMAGE_BYTES)
        return WPU_SD_ERR_SIZE;
    wpu_s1f_sha256(image, (uint16_t)len, digest);
    if (!sd_digest_equal(digest, req->expected_sha256))
        return WPU_SD_ERR_HASH;
    if (wpu_parse_header == NULL || wpu_verify == NULL)
        return WPU_SD_ERR_VERIFY;
    rc = wpu_parse_header(image, len, &hdr, NULL);
    if (rc != WPU_OK)
        return WPU_SD_ERR_VERIFY;
    mod_version = (uint32_t)image[4] | ((uint32_t)image[5] << 8);
    if (hdr.module_id != req->module_id || mod_version != req->version)
        return WPU_SD_ERR_VERIFY;
    rc = wpu_verify(image, len);
    if (rc != WPU_OK)
        return WPU_SD_ERR_VERIFY;
    return WPU_SD_OK;
}

static wpu_sd_status_t sd_map_read_error(int rc)
{
    if (rc == WPU_SD_OK)
        return WPU_SD_OK;
    if (rc == WPU_SD_ERR_MISS)
        return WPU_SD_ERR_MISS;
    if (rc == WPU_SD_ERR_NO_CARD)
        return WPU_SD_ERR_NO_CARD;
    if (rc == WPU_SD_ERR_SIZE)
        return WPU_SD_ERR_SIZE;
    if (rc == WPU_SD_ERR_PARAM)
        return WPU_SD_ERR_PARAM;
    return WPU_SD_ERR_IO;
}

wpu_sd_status_t wpu_sd_cache_load(const wpu_sd_store_ops_t *ops,
                                  const wpu_sd_rt_load_cached_t *req,
                                  uint8_t *dst, size_t dst_cap,
                                  size_t *out_len)
{
    char path[WPU_SD_PATH_MAX];
    size_t cap;
    size_t got = 0;
    int rc;
    wpu_sd_status_t st;

    if (out_len != NULL)
        *out_len = 0;
    if (ops == NULL || req == NULL || dst == NULL || dst_cap == 0 ||
        ops->is_present == NULL || ops->read_file == NULL) {
        sd_scrub(dst, dst_cap);
        return WPU_SD_ERR_PARAM;
    }
    st = wpu_sd_format_path(req->module_id, req->expected_sha256, path,
                            sizeof path);
    if (st != WPU_SD_OK) {
        sd_scrub(dst, dst_cap);
        return st;
    }
    if (ops->is_present(ops->ctx) == 0) {
        sd_scrub(dst, dst_cap);
        return WPU_SD_ERR_NO_CARD;
    }
    cap = dst_cap < WPU_SD_MAX_IMAGE_BYTES ? dst_cap : WPU_SD_MAX_IMAGE_BYTES;
    rc = ops->read_file(ops->ctx, path, dst, cap, &got);
    if (rc != WPU_SD_OK) {
        sd_scrub(dst, dst_cap);
        return sd_map_read_error(rc);
    }
    if (got < WPU_HEADER_LEN || got > cap || got > WPU_SD_MAX_IMAGE_BYTES) {
        sd_scrub(dst, dst_cap);
        return WPU_SD_ERR_SIZE;
    }
    st = sd_verify_image(dst, got, req);
    if (st != WPU_SD_OK) {
        sd_scrub(dst, dst_cap);
        return st;
    }
    if (out_len != NULL)
        *out_len = got;
    return WPU_SD_OK;
}

wpu_sd_status_t wpu_sd_cache_load_frame(const wpu_sd_store_ops_t *ops,
                                        const uint8_t *frame, size_t frame_len,
                                        uint8_t *dst, size_t dst_cap,
                                        size_t *out_len)
{
    wpu_sd_rt_load_cached_t req;
    wpu_sd_status_t st;

    if (out_len != NULL)
        *out_len = 0;
    st = wpu_sd_decode_request(frame, frame_len, &req);
    if (st != WPU_SD_OK) {
        sd_scrub(dst, dst_cap);
        return st;
    }
    return wpu_sd_cache_load(ops, &req, dst, dst_cap, out_len);
}

wpu_sd_status_t wpu_sd_cache_store(const wpu_sd_store_ops_t *ops,
                                   const wpu_sd_rt_load_cached_t *req,
                                   const uint8_t *image, size_t len)
{
    char path[WPU_SD_PATH_MAX];
    wpu_sd_status_t st;
    int rc;

    if (ops == NULL || req == NULL || image == NULL ||
        ops->is_present == NULL)
        return WPU_SD_ERR_PARAM;
    if (len < WPU_HEADER_LEN || len > WPU_SD_MAX_IMAGE_BYTES)
        return WPU_SD_ERR_SIZE;
    st = sd_verify_image(image, len, req);
    if (st != WPU_SD_OK)
        return st;
    st = wpu_sd_format_path(req->module_id, req->expected_sha256, path,
                            sizeof path);
    if (st != WPU_SD_OK)
        return st;
    if (ops->is_present(ops->ctx) == 0)
        return WPU_SD_ERR_NO_CARD;
    if (ops->write_file == NULL)
        return WPU_SD_ERR_IO;
    rc = ops->write_file(ops->ctx, path, image, len);
    if (rc == WPU_SD_OK)
        return WPU_SD_OK;
    if (rc == WPU_SD_ERR_NO_CARD)
        return WPU_SD_ERR_NO_CARD;
    return WPU_SD_ERR_IO;
}

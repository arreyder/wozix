/* test_wpu_sd_cache.c - A2-4134 HOST tests for the Core-0 MicroSD WPU
 * module cache (GH #104 Slice 1).  Compiled with -Wall -Wextra -Werror
 * -fsanitize=address,undefined by scripts/host-tests.d/test-a2-4134-wpu-sd-cache.py. */
#include "wpu_sd_cache.h"

#include "wpu_a2pico2_slot1_fast.h"

#include <stdio.h>
#include <string.h>

static unsigned checks;
static unsigned failures;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);         \
        }                                                                    \
    } while (0)

static void wr16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Build a wpu_mod_v1 image with a valid structural header and CRC over
 * code.  Caller chooses code bytes (can make verifier-unsafe code). */
static size_t build_module(uint8_t *out, uint32_t module_id,
                           uint32_t header_version, const uint8_t *code,
                           size_t code_len)
{
    memset(out, 0, WPU_HEADER_LEN + code_len);
    wr32le(out + 0, WPU_MAGIC);
    wr16le(out + 4, (uint16_t)header_version);
    wr16le(out + 6, (uint16_t)WPU_HEADER_LEN);
    wr32le(out + 8, module_id);
    wr32le(out + 12, (uint32_t)code_len);
    wr32le(out + 16, 16u);       /* mem_ceiling */
    wr32le(out + 20, 8u);        /* stack_ceiling */
    wr32le(out + 24, 100u);      /* fuel_budget */
    wr32le(out + 28, 0u);        /* caps */
    wr32le(out + 32, 0u);        /* entrypoint */
    wr32le(out + 36, wpu_crc32(code, code_len));
    wr32le(out + 40, 0u);        /* import_count */
    wr32le(out + 44, 0u);        /* reserved */
    memcpy(out + WPU_HEADER_LEN, code, code_len);
    return WPU_HEADER_LEN + code_len;
}

static void make_request(wpu_sd_request_t *req, uint32_t module_id,
                         uint32_t version, const uint8_t *image, size_t len)
{
    memset(req, 0, sizeof *req);
    req->module_id = module_id;
    req->version = version;
    wpu_s1f_sha256(image, (uint16_t)len, req->expected_sha256);
}

static int all_zero(const uint8_t *buf, size_t cap)
{
    size_t i;
    for (i = 0; i < cap; ++i)
        if (buf[i] != 0u)
            return 0;
    return 1;
}

typedef struct {
    int present;
    int read_only;
    int io_error;
    int force_size;
    int force_ok_oversize;
    int has_file;
    char path[WPU_SD_PATH_MAX];
    uint8_t data[WPU_SD_MAX_IMAGE_BYTES];
    size_t len;
    unsigned read_calls;
    unsigned write_calls;
} fake_store_t;

static void fake_init(fake_store_t *s)
{
    memset(s, 0, sizeof *s);
    s->present = 1;
}

static void fake_set_file(fake_store_t *s, const char *path,
                          const uint8_t *data, size_t len)
{
    if (strlen(path) >= sizeof s->path || len > sizeof s->data)
        return;
    memset(s->path, 0, sizeof s->path);
    memcpy(s->path, path, strlen(path) + 1u);
    memcpy(s->data, data, len);
    s->len = len;
    s->has_file = 1;
}

static int fake_is_present(void *ctx)
{
    return ((const fake_store_t *)ctx)->present;
}

static int fake_read_file(void *ctx, const char *path, uint8_t *buf,
                          size_t cap, size_t *out_len)
{
    fake_store_t *s = (fake_store_t *)ctx;
    s->read_calls++;
    if (s->io_error)
        return WPU_SD_ERR_IO;
    if (!s->has_file || strcmp(s->path, path) != 0)
        return WPU_SD_ERR_MISS;
    if (s->force_size) {
        if (out_len != NULL)
            *out_len = cap + 1u;
        return WPU_SD_ERR_SIZE;
    }
    if (s->force_ok_oversize) {
        if (out_len != NULL)
            *out_len = cap + 1u;
        return WPU_SD_OK;
    }
    if (s->len > cap) {
        if (out_len != NULL)
            *out_len = s->len;
        return WPU_SD_ERR_SIZE;
    }
    memcpy(buf, s->data, s->len);
    if (out_len != NULL)
        *out_len = s->len;
    return WPU_SD_OK;
}

static int fake_write_file(void *ctx, const char *path, const uint8_t *data,
                           size_t len)
{
    fake_store_t *s = (fake_store_t *)ctx;
    s->write_calls++;
    if (!s->present)
        return WPU_SD_ERR_NO_CARD;
    if (s->read_only || s->io_error)
        return WPU_SD_ERR_IO;
    if (strlen(path) >= sizeof s->path || len > sizeof s->data)
        return WPU_SD_ERR_SIZE;
    memset(s->path, 0, sizeof s->path);
    memcpy(s->path, path, strlen(path) + 1u);
    memcpy(s->data, data, len);
    s->len = len;
    s->has_file = 1;
    return WPU_SD_OK;
}

static const wpu_sd_store_ops_t FAKE_OPS = {
    NULL, fake_is_present, fake_read_file, fake_write_file
};

static void test_paths_and_frames(void)
{
    uint8_t sha[32];
    char path[WPU_SD_PATH_MAX];
    char small[WPU_SD_PATH_CHARS];
    wpu_sd_request_t req, dec;
    uint8_t frame[WPU_SD_REQUEST_BYTES];
    size_t i;

    memset(sha, 0, sizeof sha);
    sha[0] = 0xde; sha[1] = 0xad; sha[2] = 0xbe; sha[3] = 0xef;
    sha[4] = 0x01;
    CHECK(wpu_sd_format_path(0x00a1b2c3u, sha, path, sizeof path) ==
              WPU_SD_OK, "format path OK");
    CHECK(strcmp(path, "/WPU/00A1B2C3/DEADBEEF.WPU") == 0,
          "8.3 uppercase path exact");
    CHECK(strlen(path) == WPU_SD_PATH_CHARS, "path exactly 26 chars");
    CHECK(wpu_sd_validate_path(path) == 1, "formatted path valid");
    CHECK(wpu_sd_format_path(0u, sha, path, sizeof path) == WPU_SD_OK &&
              strcmp(path, "/WPU/00000000/DEADBEEF.WPU") == 0,
          "zero module id padded to 8 digits");
    sha[0] = 0x0a; sha[1] = 0xbc; sha[2] = 0x00; sha[3] = 0xff;
    CHECK(wpu_sd_format_path(0xffffffffu, sha, path, sizeof path) ==
              WPU_SD_OK &&
              strcmp(path, "/WPU/FFFFFFFF/0ABC00FF.WPU") == 0,
          "leading zero/hex digit formatting");
    CHECK(wpu_sd_format_path(1u, NULL, path, sizeof path) ==
              WPU_SD_ERR_PARAM, "format NULL sha rejected");
    CHECK(wpu_sd_format_path(1u, sha, NULL, sizeof path) ==
              WPU_SD_ERR_PARAM, "format NULL out rejected");
    CHECK(wpu_sd_format_path(1u, sha, small, sizeof small) ==
              WPU_SD_ERR_PARAM, "short path buffer rejected");
    CHECK(wpu_sd_validate_path(NULL) == 0, "NULL path invalid");
    CHECK(wpu_sd_validate_path("/WPU/00a1b2c3/DEADBEEF.WPU") == 0,
          "lowercase module hex rejected");
    CHECK(wpu_sd_validate_path("/WPU/00A1B2C3/deadbeef.WPU") == 0,
          "lowercase sha hex rejected");
    CHECK(wpu_sd_validate_path("/WPU/00A1B2C3/DEADBEEF.wpu") == 0,
          "lowercase extension rejected");
    CHECK(wpu_sd_validate_path("/WPU/../DEADBEEF.WPU") == 0,
          "path traversal rejected");
    CHECK(wpu_sd_validate_path("/WPU/00A1B2C3/DEADBEEF.WPU/") == 0,
          "trailing slash rejected");
    CHECK(wpu_sd_validate_path("/WPU/00A1B2C3/DEADBEEF.WP") == 0,
          "truncated extension rejected");
    CHECK(wpu_sd_validate_path("/WPU/00A1B2C3/DEADBEEF.WPU.") == 0,
          "extra char rejected");
    CHECK(wpu_sd_validate_path("/WPU/00A1B2C3/123456789.WPU") == 0,
          "long sha name rejected");
    CHECK(wpu_sd_validate_path("/WPU/00A1B2C3/DEADBEEF.WPU/extra") == 0,
          "trailing path rejected");

    memset(&req, 0, sizeof req);
    req.module_id = 0x11223344u;
    req.version = 1u;
    for (i = 0; i < 32u; ++i)
        req.expected_sha256[i] = (uint8_t)(i + 1u);
    CHECK(wpu_sd_encode_request(NULL, frame) == 0, "encode NULL req");
    CHECK(wpu_sd_encode_request(&req, NULL) == 0, "encode NULL out");
    CHECK(wpu_sd_encode_request(&req, frame) == WPU_SD_REQUEST_BYTES,
          "encode 40 bytes");
    CHECK(frame[0] == 0x44 && frame[1] == 0x33 && frame[2] == 0x22 &&
              frame[3] == 0x11, "module_id little endian");
    CHECK(frame[4] == 0x01 && frame[5] == 0x00 && frame[6] == 0x00 &&
              frame[7] == 0x00, "version little endian");
    CHECK(memcmp(frame + 8, req.expected_sha256, 32) == 0,
          "sha256 payload exact");
    memset(&dec, 0, sizeof dec);
    CHECK(wpu_sd_decode_request(frame, sizeof frame, &dec) == WPU_SD_OK,
          "decode 40-byte frame");
    CHECK(dec.module_id == req.module_id && dec.version == req.version &&
              memcmp(dec.expected_sha256, req.expected_sha256, 32) == 0,
          "frame round-trip exact");
    CHECK(wpu_sd_decode_request(frame, 39u, &dec) == WPU_SD_ERR_PARAM,
          "truncated frame rejected");
    CHECK(wpu_sd_decode_request(frame, 41u, &dec) == WPU_SD_ERR_PARAM,
          "trailing frame byte rejected");
    CHECK(wpu_sd_decode_request(frame, 0u, &dec) == WPU_SD_ERR_PARAM,
          "empty frame rejected");
    CHECK(wpu_sd_decode_request(NULL, 40u, &dec) == WPU_SD_ERR_PARAM,
          "NULL frame rejected");
    CHECK(wpu_sd_decode_request(frame, 40u, NULL) == WPU_SD_ERR_PARAM,
          "NULL decode out rejected");
}

static void test_sha_known_vectors(void)
{
    static const uint8_t abc[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
    };
    static const uint8_t empty[32] = {
        0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14,
        0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
        0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c,
        0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55
    };
    uint8_t out[32];

    wpu_s1f_sha256((const uint8_t *)"abc", 3u, out);
    CHECK(memcmp(out, abc, 32) == 0, "existing shared SHA-256 abc vector");
    wpu_s1f_sha256((const uint8_t *)"", 0u, out);
    CHECK(memcmp(out, empty, 32) == 0, "existing shared SHA-256 empty vector");
}

static void test_cache_load_and_errors(void)
{
    static const uint8_t valid_code[] = {0x01, 0x2a, 0x00, 0x00, 0x00, 0x15};
    static const uint8_t bad_code[] = {0xff};
    uint8_t image[WPU_SD_MAX_IMAGE_BYTES];
    uint8_t corrupt[WPU_SD_MAX_IMAGE_BYTES];
    uint8_t dst[WPU_SD_MAX_IMAGE_BYTES];
    uint8_t frame[WPU_SD_REQUEST_BYTES];
    wpu_sd_request_t req;
    wpu_sd_store_ops_t ops;
    fake_store_t fake;
    char path[WPU_SD_PATH_MAX];
    size_t n, got;
    uint32_t modid = 0x12345678u;

    n = build_module(image, modid, WPU_VERSION, valid_code,
                     sizeof valid_code);
    CHECK(n == 54u, "valid module size 54");
    CHECK(wpu_verify(image, n) == WPU_OK, "fixture passes wpu_verify");

    make_request(&req, modid, 1u, image, n);
    CHECK(wpu_sd_format_path(modid, req.expected_sha256, path, sizeof path) ==
              WPU_SD_OK, "fixture path formatted");
    CHECK(wpu_sd_validate_path(path) == 1, "fixture path valid");

    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0x5a, sizeof dst);
    got = 12345u;
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) == WPU_SD_OK,
          "cache hit returns OK");
    CHECK(got == n, "cache hit out_len");
    CHECK(memcmp(dst, image, n) == 0, "cache hit bytes exact");
    CHECK(fake.read_calls == 1u, "cache hit one read");

    /* Absent card. */
    fake_init(&fake);
    fake.present = 0;
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    got = 99u;
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_NO_CARD, "absent card NO_CARD");
    CHECK(all_zero(dst, sizeof dst), "absent card scrub");
    CHECK(got == 0u && fake.read_calls == 0u, "absent card no read");

    /* Cache miss. */
    fake_init(&fake);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_MISS, "cache miss MISS");
    CHECK(all_zero(dst, sizeof dst), "miss scrub");

    /* I/O error. */
    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    fake.io_error = 1;
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_IO, "I/O error IO");
    CHECK(all_zero(dst, sizeof dst), "I/O scrub");

    /* Oversized file (callback error and callback-OK with oversized len). */
    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    fake.force_size = 1;
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_SIZE, "oversized callback SIZE");
    CHECK(all_zero(dst, sizeof dst), "oversized callback scrub");
    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    fake.force_ok_oversize = 1;
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_SIZE, "oversized OK len SIZE");
    CHECK(all_zero(dst, sizeof dst), "oversized OK len scrub");

    /* Truncated file (< header). */
    fake_init(&fake);
    fake_set_file(&fake, path, image, 20u);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_SIZE, "truncated file SIZE");
    CHECK(all_zero(dst, sizeof dst), "truncated scrub");

    /* 1-bit corruption with original expected digest. */
    memcpy(corrupt, image, n);
    corrupt[n - 1u] ^= 0x01u;
    fake_init(&fake);
    fake_set_file(&fake, path, corrupt, n);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_HASH, "1-bit corrupt HASH");
    CHECK(all_zero(dst, sizeof dst), "corrupt scrub");

    /* Wrong module_id with matching SHA-256 over a valid blob. */
    make_request(&req, 0x87654321u, 1u, image, n);
    CHECK(wpu_sd_format_path(0x87654321u, req.expected_sha256, path,
                             sizeof path) == WPU_SD_OK,
          "wrong id path formatted");
    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_VERIFY, "wrong module_id VERIFY");
    CHECK(all_zero(dst, sizeof dst), "wrong module_id scrub");

    /* Wrong version with matching SHA-256 over valid blob. */
    make_request(&req, modid, 2u, image, n);
    CHECK(wpu_sd_format_path(modid, req.expected_sha256, path, sizeof path) ==
              WPU_SD_OK, "wrong version path formatted");
    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_VERIFY, "wrong version VERIFY");
    CHECK(all_zero(dst, sizeof dst), "wrong version scrub");

    /* Valid SHA-256 over structurally valid header + verifier-unsafe code. */
    n = build_module(image, modid, WPU_VERSION, bad_code, sizeof bad_code);
    make_request(&req, modid, 1u, image, n);
    CHECK(wpu_sd_format_path(modid, req.expected_sha256, path, sizeof path) ==
              WPU_SD_OK, "bad bytecode path formatted");
    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_VERIFY, "unsafe bytecode VERIFY (no trust bypass)");
    CHECK(all_zero(dst, sizeof dst), "unsafe bytecode scrub");

    /* Valid SHA-256 over bad header magic. */
    n = build_module(image, modid, WPU_VERSION, valid_code,
                     sizeof valid_code);
    image[0] ^= 0x01u;
    make_request(&req, modid, 1u, image, n);
    CHECK(wpu_sd_format_path(modid, req.expected_sha256, path, sizeof path) ==
              WPU_SD_OK, "bad magic path formatted");
    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_VERIFY, "bad header VERIFY");
    CHECK(all_zero(dst, sizeof dst), "bad header scrub");

    /* Frame load round-trip and malformed/truncated frame scrub. */
    n = build_module(image, modid, WPU_VERSION, valid_code,
                     sizeof valid_code);
    make_request(&req, modid, 1u, image, n);
    CHECK(wpu_sd_format_path(modid, req.expected_sha256, path, sizeof path) ==
              WPU_SD_OK, "frame fixture path");
    CHECK(wpu_sd_encode_request(&req, frame) == WPU_SD_REQUEST_BYTES,
          "frame encode for load_frame");
    fake_init(&fake);
    fake_set_file(&fake, path, image, n);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load_frame(&ops, frame, sizeof frame, dst,
                                  sizeof dst, &got) == WPU_SD_OK,
          "load_frame hit OK");
    CHECK(got == n && memcmp(dst, image, n) == 0, "load_frame bytes exact");
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load_frame(&ops, frame, 39u, dst, sizeof dst, &got) ==
              WPU_SD_ERR_PARAM, "load_frame truncated PARAM");
    CHECK(all_zero(dst, sizeof dst), "load_frame truncated scrub");

    /* Bad parameter scrubs when possible. */
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(NULL, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_PARAM, "NULL ops PARAM");
    CHECK(all_zero(dst, sizeof dst), "NULL ops scrub");
    ops = FAKE_OPS;
    ops.ctx = &fake;
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, NULL, dst, sizeof dst, &got) ==
              WPU_SD_ERR_PARAM, "NULL req PARAM");
    CHECK(all_zero(dst, sizeof dst), "NULL req scrub");
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, NULL, 0u, &got) ==
              WPU_SD_ERR_PARAM, "NULL dst PARAM");
}

static void test_store_roundtrip_and_graceful(void)
{
    static const uint8_t valid_code[] = {0x01, 0x2a, 0x00, 0x00, 0x00, 0x15};
    static const uint8_t bad_code[] = {0xff};
    uint8_t image[WPU_SD_MAX_IMAGE_BYTES];
    uint8_t dst[WPU_SD_MAX_IMAGE_BYTES];
    wpu_sd_request_t req;
    wpu_sd_store_ops_t ops;
    wpu_sd_store_ops_t ops_no_write;
    fake_store_t fake;
    char path[WPU_SD_PATH_MAX];
    size_t n, got;
    uint32_t modid = 0x0a0b0c0du;

    n = build_module(image, modid, WPU_VERSION, valid_code,
                     sizeof valid_code);
    make_request(&req, modid, 1u, image, n);
    CHECK(wpu_sd_format_path(modid, req.expected_sha256, path, sizeof path) ==
              WPU_SD_OK, "store path formatted");

    fake_init(&fake);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    CHECK(wpu_sd_cache_store(&ops, &req, image, n) == WPU_SD_OK,
          "store valid image OK");
    CHECK(fake.write_calls == 1u && fake.has_file == 1,
          "store wrote one file");
    CHECK(strcmp(fake.path, path) == 0 && fake.len == n &&
              memcmp(fake.data, image, n) == 0,
          "store persisted canonical path and bytes");
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) == WPU_SD_OK,
          "subsequent cache hit after store");
    CHECK(got == n && memcmp(dst, image, n) == 0,
          "stored module reloaded exact");

    /* Read-only card: graceful IO, no overwrite, load still misses cleanly. */
    fake_init(&fake);
    fake.read_only = 1;
    ops = FAKE_OPS;
    ops.ctx = &fake;
    CHECK(wpu_sd_cache_store(&ops, &req, image, n) == WPU_SD_ERR_IO,
          "store read-only graceful IO");
    CHECK(fake.has_file == 0, "store read-only did not persist");
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_MISS, "load after read-only miss");
    CHECK(all_zero(dst, sizeof dst), "read-only fallback scrub");

    /* Absent card: graceful NO_CARD. */
    fake_init(&fake);
    fake.present = 0;
    ops = FAKE_OPS;
    ops.ctx = &fake;
    CHECK(wpu_sd_cache_store(&ops, &req, image, n) == WPU_SD_ERR_NO_CARD,
          "store absent NO_CARD");
    CHECK(fake.write_calls == 0u && fake.has_file == 0,
          "store absent no write");
    memset(dst, 0xa5, sizeof dst);
    CHECK(wpu_sd_cache_load(&ops, &req, dst, sizeof dst, &got) ==
              WPU_SD_ERR_NO_CARD, "load after absent NO_CARD");
    CHECK(all_zero(dst, sizeof dst), "absent fallback scrub");

    /* Optional write_file == NULL: graceful degradation. */
    fake_init(&fake);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    ops_no_write = ops;
    ops_no_write.write_file = NULL;
    CHECK(wpu_sd_cache_store(&ops_no_write, &req, image, n) ==
              WPU_SD_ERR_IO, "store NULL write_file graceful IO");
    CHECK(fake.write_calls == 0u && fake.has_file == 0,
          "NULL write_file no write");

    /* Invalid store inputs never write. */
    fake_init(&fake);
    ops = FAKE_OPS;
    ops.ctx = &fake;
    req.expected_sha256[0] ^= 0x01u;
    CHECK(wpu_sd_cache_store(&ops, &req, image, n) == WPU_SD_ERR_HASH,
          "store wrong hash HASH");
    CHECK(fake.write_calls == 0u && fake.has_file == 0,
          "store wrong hash no write");
    make_request(&req, modid, 1u, image, n);
    CHECK(wpu_sd_cache_store(&ops, &req, image, WPU_SD_MAX_IMAGE_BYTES + 1u) ==
              WPU_SD_ERR_SIZE, "store oversized SIZE");
    CHECK(fake.write_calls == 0u, "store oversized no write");
    n = build_module(image, modid, WPU_VERSION, bad_code, sizeof bad_code);
    make_request(&req, modid, 1u, image, n);
    CHECK(wpu_sd_cache_store(&ops, &req, image, n) == WPU_SD_ERR_VERIFY,
          "store unsafe bytecode VERIFY");
    CHECK(fake.write_calls == 0u && fake.has_file == 0,
          "store unsafe no write");
    CHECK(wpu_sd_cache_store(NULL, &req, image, n) == WPU_SD_ERR_PARAM,
          "store NULL ops PARAM");
    CHECK(wpu_sd_cache_store(&ops, NULL, image, n) == WPU_SD_ERR_PARAM,
          "store NULL req PARAM");
    CHECK(wpu_sd_cache_store(&ops, &req, NULL, n) == WPU_SD_ERR_PARAM,
          "store NULL image PARAM");
}

int main(void)
{
    test_paths_and_frames();
    test_sha_known_vectors();
    test_cache_load_and_errors();
    test_store_roundtrip_and_graceful();
    if (failures != 0u) {
        printf("test_wpu_sd_cache: FAIL checks=%u failures=%u\n",
               checks, failures);
        return 1;
    }
    printf("test_wpu_sd_cache: PASS checks=%u failures=0\n", checks);
    return 0;
}

/* Host tests for the A2-3803 dynamic literal substring-count demo:
 * module builder/verifier, runtime host streaming model, fuel/chunk-boundary
 * invariants, fail-closed controls, and native-rp2350 bit-identical oracle. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wpu_mod.h"
#include "wpu_rt_host.h"
#include "wpu_substr_mod.h"
#include "wpu_substr_native.h"

static int g_failures;
static int g_checks;
static uint32_t g_rng = 0x3803c0deu;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_failures++;                                                      \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

static uint32_t rnd32(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng;
}

static uint32_t oracle_count(const uint8_t *lit, uint32_t L,
                             const uint8_t *data, size_t n)
{
    uint32_t c = 0u;
    if (n < (size_t)L)
        return 0u;
    for (size_t i = 0; i + (size_t)L <= n; i++) {
        uint32_t j = 0u;
        while (j < L && data[i + j] == lit[j])
            j++;
        if (j == L)
            c++;
    }
    return c;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t g_arena[WPU_SUBSTR_MEM_CEILING];
static uint8_t g_img[WPU_SUBSTR_MOD_MAX];

typedef struct {
    uint32_t result;
    uint32_t out_len;
    uint8_t out[4];
    uint32_t fuel_used;
    uint64_t steps;
    uint32_t chunks;
} stream_res_t;

static void fill_periodic(uint8_t *d, size_t n, const uint8_t *lit, uint32_t L)
{
    for (size_t i = 0; i < n; i++)
        d[i] = lit[i % L];
}

static void fill_sprinkled(uint8_t *d, size_t n, const uint8_t *lit, uint32_t L)
{
    for (size_t i = 0; i < n; i++)
        d[i] = (uint8_t)('a' + (rnd32() % 26u));
    for (size_t i = 0; i + L <= n; i += 37u)
        memcpy(d + i, lit, L);
}

static int run_stream_maxout(const uint8_t *lit, uint32_t L,
                             const uint8_t *data, size_t n,
                             const uint32_t *chunks, size_t nchunks,
                             uint32_t maxout, stream_res_t *out)
{
    uint16_t ilen = wpu_substr_build(lit, L, g_img, sizeof(g_img));
    wpu_rt_host_t ctx;
    int rc;
    if (ilen == 0u) {
        CHECK(0, "build failed L=%u", L);
        return -1;
    }
    rc = wpu_verify(g_img, ilen);
    if (rc != WPU_OK) {
        CHECK(0, "verify failed L=%u rc=%d", L, rc);
        return -1;
    }
    wpu_rt_host_init(&ctx, g_arena, sizeof(g_arena));
    rc = wpu_rt_host_load(&ctx, g_img, ilen);
    if (rc != WPU_S1F_ERR_OK) {
        CHECK(0, "load failed L=%u rc=%d", L, rc);
        return -1;
    }
    rc = wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, maxout);
    if (rc != WPU_S1F_ERR_OK) {
        CHECK(0, "begin failed L=%u rc=%d", L, rc);
        return -1;
    }
    uint32_t expect = oracle_count(lit, L, data, n);
    uint32_t ci = 0u;
    size_t off = 0u;
    while (off < n) {
        uint32_t csz = (chunks != NULL && nchunks > 0u)
                           ? chunks[ci % (uint32_t)nchunks]
                           : 512u;
        if (csz == 0u || csz > WPU_RT_MAX_STREAM_CHUNK_BYTES)
            csz = WPU_RT_MAX_STREAM_CHUNK_BYTES;
        size_t sz = n - off;
        if (sz > csz)
            sz = csz;
        rc = wpu_rt_host_exec_chunk(&ctx, data + off, sz);
        if (rc != WPU_S1F_ERR_OK) {
            CHECK(0, "chunk failed L=%u n=%zu off=%zu sz=%zu rc=%d",
                  L, n, off, sz, rc);
            return rc;
        }
        off += sz;
        ci++;
    }
    rc = wpu_rt_host_exec_end(&ctx);
    if (rc != WPU_S1F_ERR_OK) {
        CHECK(0, "end failed L=%u n=%zu rc=%d err=%u detail=%u",
              L, n, rc, ctx.last_err, ctx.last_detail);
        return rc;
    }
    if (ctx.result != expect) {
        CHECK(0, "result mismatch L=%u n=%zu got=%u expect=%u", L, n,
              ctx.result, expect);
        return -1;
    }
    if (ctx.out_len != maxout) {
        CHECK(0, "out_len mismatch L=%u n=%zu got=%u expect=%u", L, n,
              ctx.out_len, maxout);
        return -1;
    }
    uint8_t want[4] = {0, 0, 0, 0};
    want[0] = (uint8_t)(expect & 0xffu);
    want[1] = (uint8_t)((expect >> 8) & 0xffu);
    want[2] = (uint8_t)((expect >> 16) & 0xffu);
    want[3] = (uint8_t)((expect >> 24) & 0xffu);
    for (uint32_t i = 0u; i < ctx.out_len && i < 4u; i++)
        CHECK(ctx.out_buf[i] == want[i],
              "out[%u] mismatch L=%u n=%zu got=%u want=%u", i, L, n,
              ctx.out_buf[i], want[i]);

    /* Native-rp2350 benchmark-only reference: exact same contract/output. */
    wpu_substr_native_t ns;
    uint8_t nout[4] = {0, 0, 0, 0};
    CHECK(wpu_substr_native_begin(&ns, lit, L) == 0, "native begin L=%u", L);
    ci = 0u;
    off = 0u;
    while (off < n) {
        uint32_t csz = (chunks != NULL && nchunks > 0u)
                           ? chunks[ci % (uint32_t)nchunks]
                           : 512u;
        if (csz == 0u || csz > WPU_RT_MAX_STREAM_CHUNK_BYTES)
            csz = WPU_RT_MAX_STREAM_CHUNK_BYTES;
        size_t sz = n - off;
        if (sz > csz)
            sz = csz;
        wpu_substr_native_chunk(&ns, data + off, sz);
        off += sz;
        ci++;
    }
    uint32_t nres = wpu_substr_native_end(&ns, nout, maxout);
    CHECK(nres == expect, "native result mismatch L=%u n=%zu got=%u expect=%u",
          L, n, nres, expect);
    for (uint32_t i = 0u; i < maxout && i < 4u; i++)
        CHECK(nout[i] == want[i], "native out mismatch L=%u n=%zu i=%u",
              L, n, i);

    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->result = ctx.result;
        out->out_len = ctx.out_len;
        memcpy(out->out, ctx.out_buf, sizeof(out->out));
        out->fuel_used = WPU_SUBSTR_FUEL_BUDGET - ctx.fuel_left;
        out->steps = ctx.session_steps;
        out->chunks = ctx.chunk_count;
    }
    return WPU_S1F_ERR_OK;
}

static int run_stream(const uint8_t *lit, uint32_t L, const uint8_t *data,
                      size_t n, const uint32_t *chunks, size_t nchunks,
                      stream_res_t *out)
{
    return run_stream_maxout(lit, L, data, n, chunks, nchunks, 4u, out);
}

static void test_builder(void)
{
    static const uint8_t lit16[16] = {
        '0', '1', '2', '3', '4', '5', '6', '7',
        '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};
    for (uint32_t L = 1u; L <= 16u; L++) {
        uint8_t lit[16];
        for (uint32_t i = 0u; i < L; i++)
            lit[i] = (uint8_t)(0x20u + L * 3u + i);
        uint16_t len = wpu_substr_build(lit, L, g_img, sizeof(g_img));
        CHECK(len >= 64u + 1u && len <= WPU_SUBSTR_MOD_MAX,
              "L=%u len=%u", L, len);
        CHECK(wpu_verify(g_img, len) == WPU_OK, "L=%u verify", L);
        wpu_header_t hdr;
        const uint8_t *code = NULL;
        CHECK(wpu_parse_header(g_img, len, &hdr, &code) == WPU_OK,
              "L=%u parse", L);
        CHECK(hdr.module_id == WPU_SUBSTR_MODULE_ID, "L=%u module id", L);
        CHECK(hdr.mem_ceiling == WPU_SUBSTR_MEM_CEILING, "L=%u ceiling", L);
        CHECK(hdr.stack_ceiling == WPU_SUBSTR_STACK_CEILING, "L=%u stack", L);
        CHECK(hdr.fuel_budget == WPU_SUBSTR_FUEL_BUDGET, "L=%u fuel", L);
        CHECK(hdr.caps == (WPU_CAP_CRC32 | WPU_CAP_INPUT_LEN),
              "L=%u caps=0x%lx", L, (unsigned long)hdr.caps);
        CHECK((hdr.caps & WPU_CAP_OUT_LEN) == 0u, "L=%u OUT_LEN clear", L);
        CHECK(hdr.import_count == WPU_SUBSTR_IMPORT_COUNT,
              "L=%u imports", L);
        CHECK(le32(g_img + 48u) == WPU_HOST_CRC32, "L=%u imp0", L);
        CHECK(le32(g_img + 52u) == WPU_CAP_CRC32, "L=%u imp0cap", L);
        CHECK(le32(g_img + 56u) == WPU_HOST_INPUT_LEN, "L=%u imp1", L);
        CHECK(le32(g_img + 60u) == WPU_CAP_INPUT_LEN, "L=%u imp1cap", L);
        CHECK(code != NULL && hdr.code_len > 0u, "L=%u code", L);
        (void)code;
    }
    CHECK(wpu_substr_build(lit16, 0u, g_img, sizeof(g_img)) == 0u,
          "literal len 0 rejected");
    CHECK(wpu_substr_build(lit16, 17u, g_img, sizeof(g_img)) == 0u,
          "literal len 17 rejected");
    CHECK(wpu_substr_build(NULL, 4u, g_img, sizeof(g_img)) == 0u,
          "null literal rejected");
    CHECK(wpu_substr_build(lit16, 4u, NULL, sizeof(g_img)) == 0u,
          "null image rejected");
    uint16_t good = wpu_substr_build(lit16, 7u, g_img, sizeof(g_img));
    CHECK(good > 0u, "good build");
    CHECK(wpu_substr_build(lit16, 7u, g_img, good - 1u) == 0u,
          "small output buffer rejected");
    CHECK(wpu_crc32(g_img + 64u, le32(g_img + 12u)) == le32(g_img + 36u),
          "header CRC matches code");
}

static void test_primary_matrix(void)
{
    static uint8_t data[65536];
    static const uint8_t lit[7] = {'W', 'P', 'U', '-', 'R', 'T', '1'};
    const uint32_t T = 7u;
    uint32_t chunk = 512u;
    stream_res_t res;

    /* Empty stream, max_out_len=4 and max_out_len=0. */
    CHECK(run_stream(lit, 7u, data, 0u, &chunk, 0u, &res) == 0,
          "empty stream");
    CHECK(res.result == 0u && res.out_len == 4u &&
              res.out[0] == 0u && res.out[1] == 0u &&
              res.out[2] == 0u && res.out[3] == 0u,
          "empty output");
    CHECK(run_stream_maxout(lit, 7u, data, 0u, &T, 1u, 0u, &res) == 0,
          "empty maxout0");
    CHECK(res.result == 0u && res.out_len == 0u, "empty maxout0 out");

    /* 64 B and 4096 B boundary sweeps with sprinkled + periodic data. */
    for (size_t n = 64u; n <= 4096u; n *= 64u) {
        fill_sprinkled(data, n, lit, 7u);
        for (size_t i = 0u; i + 9u <= n; i += 97u)
            memcpy(data + i, lit, 7u);
        static const uint32_t sweep[4] = {1u, 7u, 512u, 4096u};
        for (size_t ci = 0u; ci < 4u; ci++) {
            uint32_t c = sweep[ci];
            CHECK(run_stream(lit, 7u, data, n, &c, 1u, &res) == 0,
                  "sweep n=%zu chunk=%u", n, c);
            CHECK(res.result == oracle_count(lit, 7u, data, n),
                  "sweep oracle n=%zu chunk=%u", n, c);
            CHECK(res.fuel_used <= WPU_SUBSTR_FUEL_BUDGET,
                  "sweep fuel n=%zu chunk=%u fuel=%u", n, c, res.fuel_used);
            CHECK(res.chunks == ((n + c - 1u) / c),
                  "sweep chunks n=%zu chunk=%u got=%u", n, c, res.chunks);
        }
    }

    /* Arbitrary non-matrix chunk sizes exercise the generic tail path. */
    fill_sprinkled(data, 4096u, lit, 7u);
    {
        static const uint32_t odd[5] = {2u, 3u, 5u, 6u, 13u};
        CHECK(run_stream(lit, 7u, data, 4096u, odd, 5u, &res) == 0,
              "odd chunks");
        CHECK(res.result == oracle_count(lit, 7u, data, 4096u),
              "odd chunks oracle");
    }

    /* Persistent pattern initialization across many chunks. */
    fill_sprinkled(data, 4096u, lit, 7u);
    chunk = 1u;
    CHECK(run_stream(lit, 7u, data, 4096u, &chunk, 1u, &res) == 0,
          "primary chunk=1");
    CHECK(res.fuel_used <= WPU_SUBSTR_FUEL_BUDGET,
          "primary chunk=1 fuel=%u", res.fuel_used);

    /* 64 KiB primary at 512 B (and max 4096 B) completes within fuel cap. */
    fill_periodic(data, 65536u, lit, 7u);
    chunk = 512u;
    CHECK(run_stream(lit, 7u, data, 65536u, &chunk, 1u, &res) == 0,
          "primary 64K chunk512");
    CHECK(res.result == oracle_count(lit, 7u, data, 65536u),
          "primary 64K count");
    CHECK(res.fuel_used <= WPU_SUBSTR_FUEL_BUDGET,
          "primary 64K fuel=%u", res.fuel_used);
    CHECK(res.steps <= res.fuel_used, "steps<=fuel");
    CHECK(res.chunks == 128u, "primary 64K chunks=%u", res.chunks);
    uint32_t fuel512 = res.fuel_used;
    chunk = 4096u;
    CHECK(run_stream(lit, 7u, data, 65536u, &chunk, 1u, &res) == 0,
          "primary 64K chunk4096");
    CHECK(res.result == oracle_count(lit, 7u, data, 65536u),
          "primary 64K chunk4096 count");
    CHECK(res.fuel_used <= fuel512, "chunk4096 fuel %u <= chunk512 %u",
          res.fuel_used, fuel512);

    /* 16 KiB primary repeating at 512 B. */
    fill_periodic(data, 16384u, lit, 7u);
    chunk = 512u;
    CHECK(run_stream(lit, 7u, data, 16384u, &chunk, 1u, &res) == 0,
          "primary 16K");
    CHECK(res.chunks == 32u, "primary 16K chunks");
}

static void test_edge_patterns(void)
{
    static uint8_t data[65536];
    static const uint8_t zero1[1] = {0x00};
    static const uint8_t aa[2] = {'A', 'A'};
    static const uint8_t abab[4] = {'A', 'B', 'A', 'B'};
    static const uint8_t absent[8] = {'N', 'O', 'T', 'H', 'E', 'R', 'E', '!'};
    static const uint8_t l16[16] = {
        '0', '1', '2', '3', '4', '5', '6', '7',
        '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};
    static const uint32_t sweep[4] = {1u, 7u, 512u, 4096u};
    stream_res_t res;

    /* L=1 dense all-zero 64 KiB SWAR path. */
    memset(data, 0, sizeof(data));
    uint32_t chunk = 512u;
    CHECK(run_stream(zero1, 1u, data, 65536u, &chunk, 1u, &res) == 0,
          "L1 zero 64K");
    CHECK(res.result == 65536u, "L1 zero result=%u", res.result);
    CHECK(res.fuel_used <= WPU_SUBSTR_FUEL_BUDGET,
          "L1 zero fuel=%u", res.fuel_used);
    for (size_t ci = 0u; ci < 4u; ci++) {
        uint32_t c = sweep[ci];
        CHECK(run_stream(zero1, 1u, data, 64u, &c, 1u, &res) == 0,
              "L1 sweep n=64 c=%u", c);
        CHECK(res.result == 64u, "L1 sweep result c=%u", c);
    }
    fill_sprinkled(data, 4096u, zero1, 1u);
    chunk = 7u;
    CHECK(run_stream(zero1, 1u, data, 4096u, &chunk, 1u, &res) == 0,
          "L1 sparse");
    CHECK(res.result == oracle_count(zero1, 1u, data, 4096u),
          "L1 sparse oracle");

    /* L=1 SWAR borrow regression (WPU-01): a matching byte must not leak
     * a false positive into an adjacent (p0^1) byte in the same word. */
    {
        static const uint8_t lit0[1] = {'0'};
        static const uint8_t litb[1] = {'B'};
        static const uint8_t in0123[8] = {'0', '1', '2', '3',
                                         '0', '1', '2', '3'};
        static const uint8_t inbccc[8] = {'B', 'C', 'C', 'C',
                                          'B', 'C', 'C', 'C'};
        static const uint8_t in0011[8] = {0x00, 0x01, 0x01, 0x01,
                                          0x00, 0x01, 0x01, 0x01};
        memset(data, 0, sizeof(data));
        memcpy(data, in0123, sizeof(in0123));
        for (size_t ci = 0u; ci < 4u; ci++) {
            uint32_t c = sweep[ci];
            CHECK(run_stream(lit0, 1u, data, 4u, &c, 1u, &res) == 0,
                  "L1 borrow '0' in 0123 c=%u", c);
            CHECK(res.result == 1u, "L1 borrow '0' 0123 c=%u got=%u", c,
                  res.result);
            CHECK(run_stream(lit0, 1u, data, 8u, &c, 1u, &res) == 0,
                  "L1 borrow '0' 01230123 c=%u", c);
            CHECK(res.result == 2u, "L1 borrow '0' x2 c=%u got=%u", c,
                  res.result);
        }
        memcpy(data, inbccc, sizeof(inbccc));
        chunk = 512u;
        CHECK(run_stream(litb, 1u, data, 8u, &chunk, 1u, &res) == 0,
              "L1 borrow 'B' in BCCC");
        CHECK(res.result == 2u, "L1 borrow 'B' BCCCBCCC got=%u", res.result);
        memcpy(data, in0011, sizeof(in0011));
        CHECK(run_stream(zero1, 1u, data, 8u, &chunk, 1u, &res) == 0,
              "L1 borrow 0x00 in 00 01 01 01");
        CHECK(res.result == 2u, "L1 borrow 0x00 x2 got=%u", res.result);
        /* Chained p0^1 bytes after a match must not cascade. */
        memset(data, 0x01, 64u);
        data[0] = 0x00;
        CHECK(run_stream(zero1, 1u, data, 64u, &chunk, 1u, &res) == 0,
              "L1 borrow chain");
        CHECK(res.result == 1u, "L1 borrow chain got=%u", res.result);
    }

    /* L=2 overlapping "AA": 16 KiB dense fits fuel; 64 KiB exceeds the
     * frozen 1,000,000 cap and MUST fail RT_ERR_FUEL honestly. */
    memset(data, 'A', sizeof(data));
    chunk = 512u;
    CHECK(run_stream(aa, 2u, data, 16384u, &chunk, 1u, &res) == 0,
          "L2 AA 16K");
    CHECK(res.result == 16383u, "L2 AA 16K result=%u", res.result);
    CHECK(res.fuel_used <= WPU_SUBSTR_FUEL_BUDGET, "L2 AA 16K fuel");
    for (size_t ci = 0u; ci < 4u; ci++) {
        uint32_t c = sweep[ci];
        CHECK(run_stream(aa, 2u, data, 64u, &c, 1u, &res) == 0,
              "L2 AA sweep c=%u", c);
        CHECK(res.result == 63u, "L2 AA sweep result c=%u", c);
    }
    {
        /* Direct host session to assert fuel-abort semantics at 64 KiB. */
        uint16_t ilen = wpu_substr_build(aa, 2u, g_img, sizeof(g_img));
        wpu_rt_host_t ctx;
        CHECK(ilen > 0u, "L2 build");
        wpu_rt_host_init(&ctx, g_arena, sizeof(g_arena));
        CHECK(wpu_rt_host_load(&ctx, g_img, ilen) == 0, "L2 load");
        CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) == 0,
              "L2 begin");
        int rc = 0;
        size_t off = 0u;
        while (off < 65536u) {
            rc = wpu_rt_host_exec_chunk(&ctx, data + off, 512u);
            if (rc != 0)
                break;
            off += 512u;
        }
        CHECK(rc == WPU_RT_ERR_FUEL, "L2 64K expected fuel, got %d", rc);
        CHECK(ctx.last_detail == WPU_ERR_FUEL, "L2 fuel detail=%u",
              ctx.last_detail);
        CHECK(ctx.session_active == 0, "L2 fuel aborted session");
        CHECK(ctx.has_output == 0u && ctx.out_len == 0u,
              "L2 fuel published no output");
        CHECK(wpu_rt_host_exec_end(&ctx) == WPU_RT_ERR_BAD_STATE,
              "L2 end after abort BAD_STATE");
        CHECK(ctx.loaded == 1, "L2 module preserved after fuel");
        /* Retry at 16 KiB on the same published module works. */
        CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) == 0,
              "L2 retry begin");
        for (off = 0u; off < 16384u; off += 512u)
            CHECK(wpu_rt_host_exec_chunk(&ctx, data + off, 512u) == 0,
                  "L2 retry chunk");
        CHECK(wpu_rt_host_exec_end(&ctx) == 0, "L2 retry end");
        CHECK(ctx.result == 16383u, "L2 retry result=%u", ctx.result);
    }

    /* Self-overlapping pattern "ABAB" in "ABABABAB": positions 0,2,4. */
    memset(data, 'x', 64u);
    memcpy(data + 10u, "ABABABAB", 8u);
    for (size_t ci = 0u; ci < 4u; ci++) {
        uint32_t c = sweep[ci];
        CHECK(run_stream(abab, 4u, data, 64u, &c, 1u, &res) == 0,
              "ABAB c=%u", c);
        CHECK(res.result == 3u, "ABAB result c=%u got=%u", c, res.result);
        CHECK(res.result == oracle_count(abab, 4u, data, 64u),
              "ABAB oracle c=%u", c);
    }

    /* Absent 8-byte pattern on 64 KiB alphabet data. */
    for (size_t i = 0u; i < 65536u; i++)
        data[i] = (uint8_t)('a' + (i % 26u));
    chunk = 512u;
    CHECK(run_stream(absent, 8u, data, 65536u, &chunk, 1u, &res) == 0,
          "absent 64K");
    CHECK(res.result == 0u, "absent result=%u", res.result);
    CHECK(res.fuel_used <= WPU_SUBSTR_FUEL_BUDGET, "absent fuel=%u",
          res.fuel_used);
    for (size_t ci = 0u; ci < 4u; ci++) {
        uint32_t c = sweep[ci];
        CHECK(run_stream(absent, 8u, data, 64u, &c, 1u, &res) == 0,
              "absent sweep c=%u", c);
        CHECK(res.result == 0u, "absent sweep result c=%u", c);
    }

    /* L=16 dense repeated literal on 64 KiB via overlapping 4-byte windows. */
    fill_periodic(data, 65536u, l16, 16u);
    chunk = 512u;
    CHECK(run_stream(l16, 16u, data, 65536u, &chunk, 1u, &res) == 0,
          "L16 64K");
    CHECK(res.result == (65536u / 16u), "L16 result=%u", res.result);
    CHECK(res.fuel_used <= WPU_SUBSTR_FUEL_BUDGET, "L16 fuel=%u",
          res.fuel_used);
    memset(data, 'q', 4096u);
    memcpy(data + 512u - 8u, l16 + 8u, 8u);
    memcpy(data + 512u, l16, 8u);
    static const uint32_t odd[4] = {3u, 7u, 13u, 512u};
    CHECK(run_stream(l16, 16u, data, 4096u, odd, 4u, &res) == 0,
          "L16 boundary odd");
    CHECK(res.result == oracle_count(l16, 16u, data, 4096u),
          "L16 boundary oracle");
}

static void test_states_errors_controls(void)
{
    static uint8_t data[65536];
    static const uint8_t lit[7] = {'W', 'P', 'U', '-', 'R', 'T', '1'};
    wpu_rt_host_t ctx;
    uint16_t ilen;
    int rc;

    fill_sprinkled(data, 4096u, lit, 7u);
    ilen = wpu_substr_build(lit, 7u, g_img, sizeof(g_img));
    CHECK(ilen > 0u, "state build");

    /* Unloaded/idle state errors. */
    wpu_rt_host_init(&ctx, g_arena, sizeof(g_arena));
    CHECK(wpu_rt_host_exec_chunk(&ctx, data, 7u) == WPU_RT_ERR_BAD_STATE,
          "chunk unloaded BAD_STATE");
    CHECK(wpu_rt_host_exec_end(&ctx) == WPU_RT_ERR_BAD_STATE,
          "end unloaded BAD_STATE");
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) ==
              WPU_RT_ERR_NO_MODULE,
          "begin unloaded NO_MODULE");
    CHECK(wpu_rt_host_exec_oneshot(&ctx, WPU_SUBSTR_MODULE_ID, data, 7u,
                                   4u) == WPU_RT_ERR_NO_MODULE,
          "oneshot unloaded NO_MODULE");
    CHECK(wpu_rt_host_unload(&ctx, WPU_SUBSTR_MODULE_ID) ==
              WPU_RT_ERR_NO_MODULE,
          "unload unloaded NO_MODULE");
    CHECK(wpu_rt_host_cancel(&ctx) == WPU_S1F_ERR_OK, "idle cancel OK");
    CHECK(wpu_rt_host_load(&ctx, g_img, ilen) == 0, "load valid");

    /* Failed verification leaves published module untouched. */
    {
        uint8_t bad[WPU_SUBSTR_MOD_MAX];
        memcpy(bad, g_img, ilen);
        bad[0] ^= 0x01u;
        rc = wpu_rt_host_load(&ctx, bad, ilen);
        CHECK(rc == WPU_RT_ERR_VERIFY, "bad magic verify rc=%d", rc);
        CHECK(ctx.last_detail == WPU_ERR_FORMAT, "bad magic detail=%u",
              ctx.last_detail);
        CHECK(ctx.loaded == 1, "published module survives failed load");
        (void)rc;
        memcpy(bad, g_img, ilen);
        bad[ilen - 1u] ^= 0x01u;
        CHECK(wpu_rt_host_load(&ctx, bad, ilen) == WPU_RT_ERR_VERIFY,
              "bad code CRC verify");
        CHECK(ctx.loaded == 1, "published module survives CRC fail");
    }

    /* Begin/active state machine. */
    CHECK(wpu_rt_host_exec_begin(&ctx, 0x12345678u, 4u) ==
              WPU_RT_ERR_NO_MODULE,
          "begin wrong id NO_MODULE");
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4097u) ==
              WPU_RT_ERR_BAD_PAYLOAD,
          "begin max_out_len too big");
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) == 0,
          "begin");
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) ==
              WPU_RT_ERR_BAD_STATE,
          "double begin BAD_STATE");
    CHECK(wpu_rt_host_load(&ctx, g_img, ilen) == WPU_RT_ERR_BAD_STATE,
          "load during exec BAD_STATE");
    CHECK(wpu_rt_host_unload(&ctx, WPU_SUBSTR_MODULE_ID) ==
              WPU_RT_ERR_BAD_STATE,
          "unload during exec BAD_STATE");
    CHECK(wpu_rt_host_exec_oneshot(&ctx, WPU_SUBSTR_MODULE_ID, data, 7u,
                                   4u) == WPU_RT_ERR_BAD_STATE,
          "oneshot during exec BAD_STATE");
    /* Session must still be alive after BAD_STATE attempts. */
    CHECK(wpu_rt_host_exec_chunk(&ctx, data, 512u) == 0,
          "chunk after BAD_STATE");
    CHECK(wpu_rt_host_exec_end(&ctx) == 0, "end active session");
    CHECK(ctx.result == oracle_count(lit, 7u, data, 512u), "session result");

    /* Pending output drains via FIFO and reads past OUT_LEN are zero. */
    {
        uint32_t want = ctx.result;
        uint8_t b0 = wpu_rt_host_fifo_read(&ctx);
        uint8_t b1 = wpu_rt_host_fifo_read(&ctx);
        uint8_t b2 = wpu_rt_host_fifo_read(&ctx);
        uint8_t b3 = wpu_rt_host_fifo_read(&ctx);
        CHECK(b0 == (want & 0xffu) && b1 == ((want >> 8) & 0xffu) &&
                  b2 == ((want >> 16) & 0xffu) &&
                  b3 == ((want >> 24) & 0xffu),
              "FIFO output bytes");
        CHECK(wpu_rt_host_fifo_read(&ctx) == 0u, "FIFO past end returns 0");
    }

    /* Zero-length chunk aborts active session, no output. */
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) == 0,
          "begin for zero chunk");
    CHECK(wpu_rt_host_exec_chunk(&ctx, data, 0u) ==
              WPU_RT_ERR_BAD_PAYLOAD,
          "zero chunk BAD_PAYLOAD");
    CHECK(ctx.session_active == 0, "zero chunk aborted session");
    CHECK(wpu_rt_host_exec_end(&ctx) == WPU_RT_ERR_BAD_STATE,
          "end after zero chunk abort");
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) == 0,
          "begin after zero chunk abort");

    /* Oversized chunk aborts active session. */
    CHECK(wpu_rt_host_exec_chunk(&ctx, data, 4097u) ==
              WPU_S1F_ERR_TOO_BIG,
          "oversized chunk TOO_BIG");
    CHECK(ctx.session_active == 0, "oversized chunk aborted session");

    /* Cancel active preserves module and clears output. */
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) == 0,
          "begin for cancel");
    CHECK(wpu_rt_host_exec_chunk(&ctx, data, 512u) == 0,
          "chunk before cancel");
    CHECK(wpu_rt_host_cancel(&ctx) == WPU_RT_ERR_CANCELLED,
          "cancel active CANCELLED");
    CHECK(ctx.session_active == 0 && ctx.out_len == 0u &&
              ctx.has_output == 0u,
          "cancel cleared session/output");
    CHECK(ctx.loaded == 1, "cancel preserved module");
    CHECK(wpu_rt_host_exec_end(&ctx) == WPU_RT_ERR_BAD_STATE,
          "end after cancel BAD_STATE");

    /* max_out_len=0 streaming is scalar-only. */
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 0u) == 0,
          "begin maxout0");
    CHECK(wpu_rt_host_exec_chunk(&ctx, data, 512u) == 0,
          "chunk maxout0");
    CHECK(wpu_rt_host_exec_end(&ctx) == 0, "end maxout0");
    CHECK(ctx.result == oracle_count(lit, 7u, data, 512u),
          "maxout0 result");
    CHECK(ctx.out_len == 0u && wpu_rt_host_fifo_read(&ctx) == 0u,
          "maxout0 no output");

    /* Fixed output: count > max_out_len=4 never overflows. */
    fill_periodic(data, 4096u, lit, 7u);
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) == 0,
          "begin big count");
    for (size_t off = 0u; off < 4096u; off += 512u)
        CHECK(wpu_rt_host_exec_chunk(&ctx, data + off, 512u) == 0,
              "chunk big count");
    CHECK(wpu_rt_host_exec_end(&ctx) == 0, "end big count");
    CHECK(ctx.result > 4u, "big count=%u", ctx.result);
    CHECK(ctx.out_len == 4u, "big count out_len=4");
    CHECK(le32(ctx.out_buf) == ctx.result, "big count LE output");

    /* Output invalidated by new begin. */
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) == 0,
          "begin invalidates output");
    CHECK(ctx.has_output == 0u && ctx.out_len == 0u &&
              wpu_rt_host_fifo_read(&ctx) == 0u,
          "begin invalidated FIFO");
    CHECK(wpu_rt_host_exec_chunk(&ctx, data, 64u) == 0, "chunk inv");
    CHECK(wpu_rt_host_exec_end(&ctx) == 0, "end inv");
    CHECK(ctx.has_output == 1, "end published output");
    CHECK(wpu_rt_host_cancel(&ctx) == WPU_S1F_ERR_OK, "idle cancel invalidates");
    CHECK(ctx.has_output == 0u && wpu_rt_host_fifo_read(&ctx) == 0u,
          "cancel invalidated output");

    /* One-shot path and max_out_len=0; big count fixed output. */
    CHECK(wpu_rt_host_exec_oneshot(&ctx, WPU_SUBSTR_MODULE_ID, data, 1024u,
                                   4u) == 0,
          "oneshot 1024");
    CHECK(ctx.result == oracle_count(lit, 7u, data, 1024u),
          "oneshot result");
    CHECK(ctx.out_len == 4u && le32(ctx.out_buf) == ctx.result,
          "oneshot output");
    CHECK(wpu_rt_host_exec_oneshot(&ctx, WPU_SUBSTR_MODULE_ID, data, 1024u,
                                   0u) == 0,
          "oneshot maxout0");
    CHECK(ctx.result == oracle_count(lit, 7u, data, 1024u) &&
              ctx.out_len == 0u,
          "oneshot maxout0 result");
    CHECK(wpu_rt_host_exec_oneshot(&ctx, WPU_SUBSTR_MODULE_ID, data, 4088u,
                                   4u) == 0,
          "oneshot 4088");
    CHECK(ctx.result == oracle_count(lit, 7u, data, 4088u) &&
              ctx.result > 4u && ctx.out_len == 4u,
          "oneshot 4088 fixed output count=%u", ctx.result);
    CHECK(wpu_rt_host_exec_oneshot(&ctx, WPU_SUBSTR_MODULE_ID, data, 4089u,
                                   4u) == WPU_S1F_ERR_TOO_BIG,
          "oneshot too big");
    CHECK(wpu_rt_host_exec_oneshot(&ctx, WPU_SUBSTR_MODULE_ID, data, 7u,
                                   4097u) == WPU_RT_ERR_BAD_PAYLOAD,
          "oneshot maxout too big");

    /* Unload semantics and reset invalidation. */
    CHECK(wpu_rt_host_unload(&ctx, 0x9999u) == WPU_RT_ERR_NO_MODULE,
          "unload wrong id");
    CHECK(wpu_rt_host_unload(&ctx, WPU_SUBSTR_MODULE_ID) == 0, "unload");
    CHECK(ctx.loaded == 0 && ctx.has_output == 0u, "unload cleared");
    CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) ==
              WPU_RT_ERR_NO_MODULE,
          "begin after unload NO_MODULE");
    CHECK(wpu_rt_host_load(&ctx, g_img, ilen) == 0, "reload");
    CHECK(wpu_rt_host_exec_oneshot(&ctx, WPU_SUBSTR_MODULE_ID, data, 64u,
                                   4u) == 0,
          "oneshot before reset");
    CHECK(ctx.has_output == 1, "output before reset");
    {
        uint32_t gen = ctx.reset_gen;
        CHECK(wpu_rt_host_reset(&ctx) == 0, "reset");
        CHECK(ctx.reset_gen == gen + 1u, "reset_gen bumped");
        CHECK(ctx.loaded == 0 && ctx.has_output == 0u &&
                  ctx.session_active == 0,
              "reset cleared state");
        CHECK(wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4u) ==
                  WPU_RT_ERR_NO_MODULE,
              "begin after reset NO_MODULE");
    }

    /* Controls: read-only discovery gate models and INFO descriptor. */
    {
        wpu_rt_probe_model_t m;
        memset(&m, 0, sizeof(m));
        m.offload_enabled = 1;
        CHECK(wpu_rt_probe_route(&m) == WPU_RT_ROUTE_SW &&
                  m.register_writes == 0u && m.lease_creates == 0u,
              "stock probe SW zero writes");
        m.id0 = 0x57u;
        m.id1 = 0x50u;
        m.slot = 1u;
        m.caps = 0x1fu; /* 412f79da legacy card */
        CHECK(wpu_rt_probe_route(&m) == WPU_RT_ROUTE_SW &&
                  m.register_writes == 0u && m.lease_creates == 0u,
              "412f79da CAPS=0x1F SW zero writes");
        m.caps = WPU_S1F_CAPS_RUNTIME;
        CHECK(wpu_rt_probe_route(&m) == WPU_RT_ROUTE_RUNTIME &&
                  m.register_writes == 0u && m.lease_creates == 0u,
              "runtime probe route RUNTIME read-only");
        m.offload_enabled = 0;
        CHECK(wpu_rt_probe_route(&m) == WPU_RT_ROUTE_SW &&
                  m.register_writes == 0u && m.lease_creates == 0u,
              "WOZIX_NO_OFFLOAD forces SW zero writes");
        /* wozix-no-offload control: native-65c02/native-C SW result is exact. */
        wpu_substr_native_t ns;
        uint8_t request[14] = {'W', 'P', 'U', '-', 'R', 'T', '1',
                               'W', 'P', 'U', '-', 'R', 'T', '1'};
        uint8_t nout[4] = {0};
        CHECK(wpu_substr_native_begin(&ns, lit, 7u) == 0,
              "no-offload native begin");
        wpu_substr_native_chunk(&ns, request, sizeof(request));
        uint32_t nr = wpu_substr_native_end(&ns, nout, 4u);
        CHECK(nr == 2u && le32(nout) == 2u,
              "no-offload native result=%u", nr);
    }
    CHECK(wpu_rt_host_info(WPU_RT_INFO_SIGNATURE) == WPU_RT_SIGNATURE,
          "INFO signature");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_ABI_VERSION) == WPU_RT_ABI_VERSION,
          "INFO version");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_MODULE_BYTES) == 4208u,
          "INFO max module");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_ARENA_BYTES) == 65536u,
          "INFO max arena");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_INSTRUCTION_BUDGET) == 1000000u,
          "INFO max fuel");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_STACK_ENTRIES) == 256u,
          "INFO stack");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_LOAD_CHUNK_BYTES) == 4096u,
          "INFO load chunk");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_STREAM_CHUNK_BYTES) == 4096u,
          "INFO stream chunk");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_EXEC_ONESHOT_BYTES) == 4088u,
          "INFO oneshot");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_OUTPUT_BYTES) == 4096u,
          "INFO output");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_MAX_MODULES) == 3u,
          "INFO modules");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_STREAM_WINDOW_BYTES) == 4096u,
          "INFO window");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_FEATURE_FLAGS) == 0x07u,
          "INFO features");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_STAGE_BYTES) == 4096u,
          "INFO stage");
    CHECK(wpu_rt_host_info(WPU_RT_INFO_SELECTOR_COUNT) == 0u,
          "INFO unknown selector 0");
}

static void test_random_differential(void)
{
    static uint8_t data[1024];
    uint8_t lit[16];
    for (uint32_t iter = 0u; iter < 240u; iter++) {
        uint32_t L = 1u + (rnd32() % 16u);
        size_t n = (size_t)(rnd32() % 600u);
        for (uint32_t i = 0u; i < L; i++)
            lit[i] = (uint8_t)(rnd32() & 0xffu);
        for (size_t i = 0u; i < n; i++)
            data[i] = (uint8_t)('A' + (rnd32() % 4u));
        for (size_t k = 0u; k < 12u && n >= L; k++) {
            size_t pos = (size_t)(rnd32() % (uint32_t)(n - L + 1u));
            memcpy(data + pos, lit, L);
        }
        uint32_t chunks[8];
        size_t nch = 1u + (rnd32() % 8u);
        for (size_t i = 0u; i < nch; i++)
            chunks[i] = 1u + (rnd32() % 37u);
        stream_res_t res;
        int rc = run_stream(lit, L, data, n, chunks, nch, &res);
        CHECK(rc == 0, "fuzz iter=%u L=%u n=%zu rc=%d", iter, L, n, rc);
    }
}

int main(void)
{
    test_builder();
    test_primary_matrix();
    test_edge_patterns();
    test_states_errors_controls();
    test_random_differential();
    printf("test_wpu_substr: checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

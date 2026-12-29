/* test_wpu_rt_fast.c - A2-3971 dynamic runtime Slice 1 (RFC #125 gh#17).
 * HOST model of the Slot-1 fast-plane runtime ops 0x10..0x1A through
 * the real $C090 register write/read surface: CAPS bit5, synchronous
 * INFO, staged LOAD/verify/atomic publish, one-shot + streaming EXEC
 * with carried fuel, CANCEL/UNLOAD/reset generation invalidation,
 * 3-slot exhaustion/eviction, and legacy ops 1..8 preservation.
 * Modules: wpu-runtime substring-count builder (id 0xA270). */
#include "wpu_a2pico2_slot1_fast.h"
#include "wpu_mod.h"
#include "wpu_substr_mod.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static uint32_t rd_result(wpu_a2pico2_slot1_fast_t *f)
{
    return (uint32_t)wpu_a2pico2_slot1_fast_read(f, 0xAu) |
           ((uint32_t)wpu_a2pico2_slot1_fast_read(f, 0xBu) << 8) |
           ((uint32_t)wpu_a2pico2_slot1_fast_read(f, 0xCu) << 16) |
           ((uint32_t)wpu_a2pico2_slot1_fast_read(f, 0xDu) << 24);
}

static uint16_t rd_outlen(wpu_a2pico2_slot1_fast_t *f)
{
    return (uint16_t)(wpu_a2pico2_slot1_fast_read(f, 0xEu) |
           ((uint16_t)wpu_a2pico2_slot1_fast_read(f, 0xFu) << 8));
}

static uint8_t rd_status(wpu_a2pico2_slot1_fast_t *f)
{
    return wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
}

/* Stage payload + OP + IN_LEN + START, drive poll/worker to DONE|ERR.
 * Returns the STATUS code; result and out_len filled on DONE. No CLEAR:
 * idle CLEAR would (correctly) abort an in-flight load/session. */
static uint8_t rt_cmd(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                      const uint8_t *payload, uint16_t len,
                      uint32_t *result, uint8_t *out, uint16_t *out_len)
{
    uint16_t i;
    unsigned guard = 0;
    uint8_t st;

    for (i = 0; i < len; i++)
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    st = rd_status(f);
    if (st & WPU_S1F_STATUS_BUSY) {
        while (guard++ < 200000u) {
            wpu_a2pico2_slot1_fast_poll(f);
            st = rd_status(f);
            if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0)
                break;
            (void)wpu_a2pico2_slot1_fast_worker_step(f,
                                                     WPU_RT_WORKER_QUANTUM);
            wpu_a2pico2_slot1_fast_poll(f);
            st = rd_status(f);
            if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0)
                break;
        }
        CHECK(guard < 200000u);
    }
    if (result != NULL)
        *result = rd_result(f);
    if (out_len != NULL)
        *out_len = rd_outlen(f);
    if (out != NULL && out_len != NULL) {
        for (i = 0; i < *out_len; i++)
            out[i] = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_FIFO);
    }
    return (uint8_t)(st & WPU_S1F_STATUS_CODE_MASK);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static uint8_t rt_load(wpu_a2pico2_slot1_fast_t *f, const uint8_t *img,
                       uint16_t img_len, uint32_t id, uint16_t chunk)
{
    uint8_t hdr[6];
    uint16_t off = 0;
    uint8_t code;

    wr32(hdr, id);
    wr16(hdr + 4, img_len);
    code = rt_cmd(f, WPU_S1F_OP_RT_LOAD_BEGIN, hdr, 6, NULL, NULL, NULL);
    if (code != WPU_S1F_ERR_OK)
        return code;
    while (off < img_len) {
        uint16_t n = (uint16_t)(img_len - off);
        if (n > chunk)
            n = chunk;
        code = rt_cmd(f, WPU_S1F_OP_RT_LOAD_CHUNK, img + off, n,
                      NULL, NULL, NULL);
        if (code != WPU_S1F_ERR_OK)
            return code;
        off = (uint16_t)(off + n);
    }
    return rt_cmd(f, WPU_S1F_OP_RT_LOAD_END, NULL, 0, NULL, NULL, NULL);
}

static uint8_t rt_exec_hdr(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                           uint32_t id, uint16_t max_out, uint16_t flags,
                           const uint8_t *in, uint16_t in_len,
                           uint32_t *result, uint8_t *out,
                           uint16_t *out_len)
{
    uint8_t payload[WPU_S1F_MAX_INPUT];

    wr32(payload, id);
    wr16(payload + 4, max_out);
    wr16(payload + 6, flags);
    if (in_len > 0u)
        memcpy(payload + 8, in, in_len);
    return rt_cmd(f, op, payload, (uint16_t)(8u + in_len), result, out,
                  out_len);
}

static void rt_reset(wpu_a2pico2_slot1_fast_t *f)
{
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_RESET);
    wpu_a2pico2_slot1_fast_poll(f);
}

static uint32_t count_overlapping(const uint8_t *data, uint32_t len,
                                  const uint8_t *pat, uint32_t plen)
{
    uint32_t i, n = 0;

    if (plen == 0u || len < plen)
        return 0u;
    for (i = 0; i + plen <= len; i++) {
        if (memcmp(data + i, pat, plen) == 0)
            n++;
    }
    return n;
}

static uint32_t rt_info(wpu_a2pico2_slot1_fast_t *f, uint16_t sel)
{
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, WPU_S1F_OP_RT_INFO);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)sel);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(sel >> 8));
    return rd_result(f);
}

static void test_info_and_caps(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static const uint32_t expect[14] = {
        0x54525057u, 0x00000100u, 4208u, 65536u, 1000000u, 256u,
        4096u, 4096u, 4088u, 4096u, 3u, 4096u, 0x07u, 4096u
    };
    uint8_t st_before;
    uint16_t i;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) ==
          WPU_S1F_CAPS_RUNTIME);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_RES_HANDLES) != 0u);
    CHECK(wpu_rt_fast_available() == 1);
    for (i = 0; i < 14u; i++)
        CHECK(rt_info(&f, i) == expect[i]);
    CHECK(rt_info(&f, 14u) == 0u);
    CHECK(rt_info(&f, 0xFFFFu) == 0u);
    /* INFO preserves STATUS and does not set DONE/BUSY/ERR. */
    st_before = rd_status(&f);
    (void)rt_info(&f, 0u);
    CHECK(rd_status(&f) == st_before);
    /* CTRL.START with OP=INFO is a no-op (RESULT keeps last INFO). */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(rd_status(&f) == st_before);
    CHECK(rd_result(&f) == 0x54525057u);
}

static uint16_t build_substr(uint8_t *img, size_t cap, const char *lit)
{
    uint16_t len = wpu_substr_build((const uint8_t *)lit,
                                    (uint32_t)strlen(lit), img, cap);
    CHECK(len != 0u);
    CHECK(wpu_verify(img, len) == WPU_OK);
    return len;
}

static void test_load_exec_oneshot(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    static uint8_t data[1000];
    uint8_t out[8];
    uint16_t img_len, out_len = 0;
    uint32_t result = 0, expect;
    uint8_t code;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    code = rt_load(&f, img, img_len, 0xA270u, 512u);
    CHECK(code == WPU_S1F_ERR_OK);
    memset(data, 'x', sizeof data);
    memcpy(data + 10, "WPU-RT1", 7);
    memcpy(data + 500, "WPU-RT1", 7);
    memcpy(data + 993, "WPU-RT1", 7);
    expect = count_overlapping(data, sizeof data,
                               (const uint8_t *)"WPU-RT1", 7);
    CHECK(expect == 3u);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       data, (uint16_t)sizeof data, &result, out,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == expect);
    CHECK(out_len == 4u);
    CHECK(((uint32_t)out[0] | ((uint32_t)out[1] << 8) |
          ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24)) == expect);
    /* FIFO drained: further reads return 0. */
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0u);
    /* INFO between jobs preserves pending output state semantics:
     * after drain, INFO still answers and STATUS untouched. */
    {
        uint8_t st = rd_status(&f);
        CHECK(rt_info(&f, 0u) == WPU_RT_SIGNATURE);
        CHECK(rd_status(&f) == st);
    }
    /* Overlapping-count replace: same id, pattern "AA" over "AAAA". */
    img_len = build_substr(img, sizeof img, "AA");
    code = rt_load(&f, img, img_len, 0xA270u, 4096u);
    CHECK(code == WPU_S1F_ERR_OK);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"AAAA", 4, &result, out,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == 3u);
}

static void test_streaming_invariance(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    static uint8_t data[8192];
    uint32_t data_len;
    uint8_t out[8];
    uint16_t img_len, out_len = 0;
    uint32_t result = 0, expect;
    uint8_t code;
    unsigned ci;
    static const uint16_t chunks[] = {1u, 7u, 512u, 4096u};

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    memset(data, 'y', sizeof data);
    memcpy(data + 0, "WPU-RT1", 7);
    memcpy(data + 100, "WPU-RT1", 7);
    memcpy(data + 4000, "WPU-RT1", 7);
    memcpy(data + 4093, "WPU-RT1", 7); /* crosses the 4096 window */
    memcpy(data + 8185, "WPU-RT1", 7);
    /* Full {1,7,512,4096} sweep over a 4096 B vector (per-chunk VM
     * entry cost keeps total fuel under the 1,000,000 budget);
     * the 8192 B vector runs at 512 B chunks below. */
    data_len = 4096u;
    expect = count_overlapping(data, data_len,
                               (const uint8_t *)"WPU-RT1", 7);
    CHECK(expect == 3u);
    for (ci = 0; ci < sizeof chunks / sizeof chunks[0]; ci++) {
        uint16_t chunk = chunks[ci];
        uint32_t off = 0;

        code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC_BEGIN, 0xA270u, 4, 0,
                           NULL, 0, &result, NULL, &out_len);
        CHECK(code == WPU_S1F_ERR_OK);
        CHECK(result == 0u);
        CHECK(out_len == 0u);
        while (off < data_len) {
            uint16_t n = (uint16_t)(data_len - off);
            if (n > chunk)
                n = chunk;
            code = rt_cmd(&f, WPU_S1F_OP_RT_EXEC_CHUNK, data + off, n,
                          &result, NULL, &out_len);
            CHECK(code == WPU_S1F_ERR_OK);
            CHECK(out_len == 0u);
            off += n;
        }
        code = rt_cmd(&f, WPU_S1F_OP_RT_EXEC_END, NULL, 0, &result, out,
                      &out_len);
        CHECK(code == WPU_S1F_ERR_OK);
        CHECK(result == expect);
        CHECK(out_len == 4u);
        CHECK((uint32_t)out[0] == expect);
    }
    /* 8192 B at 512 B chunks: window-crossing pattern included. */
    data_len = 8192u;
    expect = count_overlapping(data, data_len,
                               (const uint8_t *)"WPU-RT1", 7);
    CHECK(expect == 5u);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC_BEGIN, 0xA270u, 4, 0,
                      NULL, 0, NULL, NULL, NULL) == WPU_S1F_ERR_OK);
    {
        uint32_t off = 0;
        while (off < data_len) {
            code = rt_cmd(&f, WPU_S1F_OP_RT_EXEC_CHUNK, data + off, 512u,
                          &result, NULL, &out_len);
            CHECK(code == WPU_S1F_ERR_OK);
            off += 512u;
        }
    }
    code = rt_cmd(&f, WPU_S1F_OP_RT_EXEC_END, NULL, 0, &result, out,
                  &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == expect);
    /* Zero-chunk stream: BEGIN + END is a legal empty input. */
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC_BEGIN, 0xA270u, 4, 0,
                      NULL, 0, NULL, NULL, NULL) == WPU_S1F_ERR_OK);
    code = rt_cmd(&f, WPU_S1F_OP_RT_EXEC_END, NULL, 0, &result, out,
                  &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == 0u);
}

static void test_malformed(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    static uint8_t bad[WPU_RT_MAX_MODULE_BYTES];
    uint8_t hdr[6];
    uint16_t img_len;
    uint32_t result = 0;
    uint8_t code;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);

    /* Corrupt-code module under the same id: VERIFY, old image lives. */
    memcpy(bad, img, img_len);
    bad[img_len - 1] ^= 0xFFu;
    CHECK(wpu_verify(bad, img_len) != WPU_OK);
    code = rt_load(&f, bad, img_len, 0xA270u, 4096u);
    CHECK(code == WPU_RT_ERR_VERIFY);
    CHECK(rd_result(&f) != 0u); /* RESULT carries WPU_ERR_* detail */
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"xxWPU-RT1xx", 11, &result, NULL,
                       NULL);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == 1u);

    /* Truncated load: LOAD_END before total received. */
    wr32(hdr, 0xA270u);
    wr16(hdr + 4, img_len);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_BEGIN, hdr, 6, NULL, NULL,
                 NULL) == WPU_S1F_ERR_OK);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CHUNK, img, 16, NULL, NULL,
                 NULL) == WPU_S1F_ERR_OK);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_END, NULL, 0, NULL, NULL,
                 NULL) == WPU_RT_ERR_TRUNCATED);

    /* Oversized / zero total_len at LOAD_BEGIN. */
    wr16(hdr + 4, (uint16_t)(WPU_RT_MAX_MODULE_BYTES + 1u));
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_BEGIN, hdr, 6, NULL, NULL,
                 NULL) == WPU_S1F_ERR_TOO_BIG);
    wr16(hdr + 4, 0u);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_BEGIN, hdr, 6, NULL, NULL,
                 NULL) == WPU_RT_ERR_BAD_PAYLOAD);

    /* Chunk overflow terminates the load; a fresh BEGIN then works. */
    wr16(hdr + 4, 20u);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_BEGIN, hdr, 6, NULL, NULL,
                 NULL) == WPU_S1F_ERR_OK);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CHUNK, img, 21, NULL, NULL,
                 NULL) == WPU_RT_ERR_BAD_PAYLOAD);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CHUNK, img, 1, NULL, NULL,
                 NULL) == WPU_RT_ERR_BAD_STATE);
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);

    /* EXEC of unknown id, nonzero flags, reserved opcodes. */
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xDEADu, 4, 0,
                      (const uint8_t *)"x", 1, &result, NULL,
                      NULL) == WPU_RT_ERR_NO_MODULE);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 1,
                      (const uint8_t *)"x", 1, &result, NULL,
                      NULL) == WPU_RT_ERR_BAD_PAYLOAD);
    CHECK(rt_cmd(&f, 0x23u, NULL, 0, NULL, NULL,
                 NULL) == WPU_RT_ERR_UNSUPPORTED);
    CHECK(rt_cmd(&f, 0x2Fu, NULL, 0, NULL, NULL,
                 NULL) == WPU_RT_ERR_UNSUPPORTED);
    CHECK(rt_cmd(&f, 0x09u, NULL, 0, NULL, NULL,
                 NULL) == WPU_S1F_ERR_NO_OP); /* legacy gap frozen */
    /* CHUNK/END without BEGIN. */
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_EXEC_CHUNK, (const uint8_t *)"x", 1,
                 NULL, NULL, NULL) == WPU_RT_ERR_BAD_STATE);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_EXEC_END, NULL, 0, NULL, NULL,
                 NULL) == WPU_RT_ERR_BAD_STATE);
}

static void test_fuel_exhaustion(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    uint16_t img_len;
    uint32_t result = 0;
    uint8_t code;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    wr32(img + 8, 0xA271u);  /* module_id */
    wr32(img + 24, 1u);      /* fuel_budget = 1 */
    CHECK(wpu_verify(img, img_len) == WPU_OK);
    CHECK(rt_load(&f, img, img_len, 0xA271u, 4096u) == WPU_S1F_ERR_OK);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA271u, 4, 0,
                       (const uint8_t *)"WPU-RT1", 7, &result, NULL,
                       NULL);
    CHECK(code == WPU_RT_ERR_FUEL);
    CHECK(result == (uint32_t)WPU_ERR_FUEL);
    /* Module stays published after a fuel error. */
    code = rt_cmd(&f, WPU_S1F_OP_RT_UNLOAD,
                  (const uint8_t *)"\x71\xA2\x00\x00", 4, NULL, NULL,
                  NULL);
    CHECK(code == WPU_S1F_ERR_OK);
}

static void test_cancel_unload_reset(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    uint8_t out[8];
    uint16_t img_len, out_len = 0, i;
    uint32_t result = 0;
    uint8_t code;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);

    /* Busy CTRL.CANCEL: stage a chunk, START, cancel before worker. */
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC_BEGIN, 0xA270u, 4, 0,
                      NULL, 0, NULL, NULL, NULL) == WPU_S1F_ERR_OK);
    for (i = 0; i < 7u; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO,
                                     (uint8_t)"WPU-RT1"[i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP,
                                 WPU_S1F_OP_RT_EXEC_CHUNK);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, 7u);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0u);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK((rd_status(&f) & WPU_S1F_STATUS_BUSY) != 0u);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CANCEL);
    wpu_a2pico2_slot1_fast_poll(&f);
    CHECK(rd_status(&f) == (uint8_t)(WPU_S1F_STATUS_ERR |
                                     WPU_RT_ERR_CANCELLED));
    (void)wpu_a2pico2_slot1_fast_worker_step(&f, 64u);
    wpu_a2pico2_slot1_fast_poll(&f);
    CHECK(rd_status(&f) == (uint8_t)(WPU_S1F_STATUS_ERR |
                                     WPU_RT_ERR_CANCELLED));
    /* Session gone; module preserved and re-executable. */
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_EXEC_CHUNK, (const uint8_t *)"x", 1,
                 NULL, NULL, NULL) == WPU_RT_ERR_BAD_STATE);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"WPU-RT1", 7, &result, out,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == 1u);

    /* Idle CTRL.CANCEL: DONE|OK, pending output invalidated. */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CANCEL);
    CHECK(rd_status(&f) == WPU_S1F_STATUS_DONE);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0u);

    /* UNLOAD during an exec session: BAD_STATE, session survives. */
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC_BEGIN, 0xA270u, 4, 0,
                      NULL, 0, NULL, NULL, NULL) == WPU_S1F_ERR_OK);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_UNLOAD,
                 (const uint8_t *)"\x70\xA2\x00\x00", 4, NULL, NULL,
                 NULL) == WPU_RT_ERR_BAD_STATE);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_EXEC_CHUNK,
                 (const uint8_t *)"WPU-RT1", 7, &result, NULL,
                 NULL) == WPU_S1F_ERR_OK);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_EXEC_END, NULL, 0, &result, out,
                 &out_len) == WPU_S1F_ERR_OK);
    CHECK(result == 1u);

    /* RT_CANCEL preserves modules; UNLOAD then removes. */
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_CANCEL, NULL, 0, NULL, NULL,
                 NULL) == WPU_S1F_ERR_OK);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_UNLOAD,
                 (const uint8_t *)"\x70\xA2\x00\x00", 4, NULL, NULL,
                 NULL) == WPU_S1F_ERR_OK);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"x", 1, &result, NULL,
                      NULL) == WPU_RT_ERR_NO_MODULE);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_UNLOAD,
                 (const uint8_t *)"\x70\xA2\x00\x00", 4, NULL, NULL,
                 NULL) == WPU_RT_ERR_NO_MODULE);

    /* RESET generation-invalidates: NO_MODULE until reload. */
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    rt_reset(&f);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"x", 1, &result, NULL,
                      NULL) == WPU_RT_ERR_NO_MODULE);
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, NULL,
                      NULL) == WPU_S1F_ERR_OK);
}

static void test_slot_exhaustion_and_legacy(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    uint8_t out[32];
    uint16_t img_len, out_len = 0;
    uint32_t result = 0, id;
    uint8_t code;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    for (id = 0xA270u; id <= 0xA272u; id++) {
        wr32(img + 8, id);
        CHECK(rt_load(&f, img, img_len, id, 4096u) == WPU_S1F_ERR_OK);
        CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, id, 4, 0,
                          (const uint8_t *)"WPU-RT1", 7, &result, NULL,
                          NULL) == WPU_S1F_ERR_OK);
        CHECK(result == 1u);
    }
    /* Fourth distinct id evicts the round-robin cursor slot (0). */
    wr32(img + 8, 0xA273u);
    CHECK(rt_load(&f, img, img_len, 0xA273u, 4096u) == WPU_S1F_ERR_OK);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"x", 1, &result, NULL,
                      NULL) == WPU_RT_ERR_NO_MODULE);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA273u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, NULL,
                      NULL) == WPU_S1F_ERR_OK);

    /* Legacy plane untouched: CRC32 one-shot + stream still work. */
    code = rt_cmd(&f, WPU_S1F_OP_CRC32,
                  (const uint8_t *)"123456789", 9, &result, out,
                  &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == 0xCBF43926u);
    CHECK(out_len == 4u);
    CHECK(rt_cmd(&f, WPU_S1F_OP_CRC32_INIT, (const uint8_t *)"1234", 4,
                 NULL, NULL, NULL) == WPU_S1F_ERR_OK);
    CHECK(rt_cmd(&f, WPU_S1F_OP_CRC32_UPDATE, (const uint8_t *)"56789",
                 5, NULL, NULL, NULL) == WPU_S1F_ERR_OK);
    code = rt_cmd(&f, WPU_S1F_OP_CRC32_FINAL, NULL, 0, &result, out,
                  &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == 0xCBF43926u);
}

/* Stage + START an RT command without driving the worker (the
 * mid-flight window: Core 0 has not run the job yet). */
static void rt_stage(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                     const uint8_t *payload, uint16_t len)
{
    uint16_t i;

    for (i = 0; i < len; i++)
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(wpu_a2pico2_slot1_fast_busy(f));
}

static void drive_quiet(wpu_a2pico2_slot1_fast_t *f)
{
    unsigned guard = 0;

    while (guard++ < 100000u) {
        (void)wpu_a2pico2_slot1_fast_worker_step(f, WPU_RT_WORKER_QUANTUM);
        wpu_a2pico2_slot1_fast_poll(f);
        if (!wpu_a2pico2_slot1_fast_busy(f))
            break;
    }
    CHECK(guard < 100000u);
}

/* A2-4001 judge FW-02/FW-03/FW-04/FW-05 regression tests. */
static void test_abort_races_and_stale_output(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    uint8_t out[8];
    uint8_t payload[16];
    uint16_t img_len, out_len = 0;
    uint32_t result = 0;
    uint8_t code;
    unsigned i;
    int slot = -1;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "AA");
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);

    /* Baseline EXEC with output left undrained (out == NULL). */
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"AAAA", 4, &result, NULL,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == 3u && out_len == 4u);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 3u);

    /* FW-03: error-after-output must not leave bytes drainable. */
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xDEADu, 4, 0,
                       (const uint8_t *)"AAAA", 4, &result, out,
                       &out_len);
    CHECK(code == WPU_RT_ERR_NO_MODULE);
    CHECK(rd_status(&f) == (WPU_S1F_STATUS_ERR | WPU_RT_ERR_NO_MODULE));
    CHECK(rd_outlen(&f) == 0u);
    for (i = 0; i < 4u; i++)
        CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0u);

    /* FW-03: a non-output RT command (LOAD_BEGIN) after output
     * publishes OUT_LEN=0 and no drainable bytes. */
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"AAAA", 4, &result, NULL,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK && out_len == 4u);
    wr32(payload, 0xA271u);
    wr16(payload + 4, 16u);
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_BEGIN, payload, 6, NULL, NULL,
                  &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(out_len == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0u);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_ABORT, NULL, 0, NULL, NULL,
                 NULL) == WPU_S1F_ERR_OK);

    /* FW-05: one-shot input beyond the module mem_ceiling fails
     * TOO_BIG (white-box ceiling shrink; max_out == ceiling). */
    for (i = 0; i < WPU_RT_MAX_MODULES; i++) {
        if (f.rt_slots[i].loaded != 0u &&
            f.rt_slots[i].module_id == 0xA270u)
            slot = (int)i;
    }
    CHECK(slot >= 0);
    if (slot >= 0) {
        uint32_t saved = f.rt_slots[slot].mem_ceiling;
        f.rt_slots[slot].mem_ceiling = 2u;
        code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 2, 0,
                           (const uint8_t *)"AAAA", 4, &result, NULL,
                           NULL);
        CHECK(code == WPU_S1F_ERR_TOO_BIG);
        f.rt_slots[slot].mem_ceiling = saved;
    }

    /* FW-02: mid-flight IRQ abort of a staged EXEC. The worker runs
     * the stale job afterwards; nothing may publish, and the next
     * RT job reconciles the reset (module gone, no resurrection). */
    wr32(payload, 0xA270u);
    wr16(payload + 4, 4u);
    wr16(payload + 6, 0u);
    memcpy(payload + 8, "AAAA", 4);
    rt_stage(&f, WPU_S1F_OP_RT_EXEC, payload, 12);
    wpu_a2pico2_slot1_fast_irq_abort(&f);
    wpu_a2pico2_slot1_fast_poll(&f);
    drive_quiet(&f);
    CHECK(rd_status(&f) == 0u);
    CHECK(rd_outlen(&f) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0u);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"AAAA", 4, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_NO_MODULE);

    /* FW-02: mid-flight CTRL.CANCEL preserves the module; the
     * cancelled job publishes nothing, the next EXEC works. */
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    rt_stage(&f, WPU_S1F_OP_RT_EXEC, payload, 12);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CANCEL);
    wpu_a2pico2_slot1_fast_poll(&f);
    drive_quiet(&f);
    CHECK(rd_status(&f) ==
          (WPU_S1F_STATUS_ERR | WPU_RT_ERR_CANCELLED));
    CHECK(rd_outlen(&f) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0u);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"AAAA", 4, &result, out,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK && result == 3u && out_len == 4u);

    /* FW-04: IRQ after queued CANCEL classifies as plain reset
     * (idle STATUS=0, module invalidated), not ERR|CANCELLED. */
    rt_stage(&f, WPU_S1F_OP_RT_EXEC, payload, 12);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CANCEL);
    wpu_a2pico2_slot1_fast_irq_abort(&f);
    wpu_a2pico2_slot1_fast_poll(&f);
    drive_quiet(&f);
    CHECK(rd_status(&f) == 0u);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"AAAA", 4, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_NO_MODULE);

    /* A2-4002 FW-09: irq_abort bumps rt_reset_gen directly, with
     * no poll/apply needed, so a reset preempting s1f_apply_abort
     * can never be wiped. A CTRL.CANCEL written after the pending
     * hardware reset must not resurrect module state: the next
     * EXEC reconciles the reset (module gone). */
    {
        uint32_t g0 = f.rt_reset_gen;

        CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
        rt_stage(&f, WPU_S1F_OP_RT_EXEC, payload, 12);
        wpu_a2pico2_slot1_fast_irq_abort(&f);
        CHECK(f.rt_reset_gen == g0 + 1u);
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL,
                                     WPU_S1F_CTRL_CANCEL);
        wpu_a2pico2_slot1_fast_poll(&f);
        drive_quiet(&f);
        CHECK(f.abort_pending == 0u);
        CHECK(f.rt_reset_gen > g0);
        code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                           (const uint8_t *)"AAAA", 4, &result, NULL,
                           NULL);
        CHECK(code == WPU_RT_ERR_NO_MODULE);
    }

    /* A2-4002 FW-08: rt_reconcile_gens() must reconcile strictly
     * against the per-job handoff snapshot, never the live
     * counters. White-box: bump the live rt_reset_gen after the
     * snapshot (an abort of the in-flight job itself); a direct
     * exec must execute against the stale snapshot without
     * swallowing the bump into rt_seen_*, and the next bus job
     * (fresh snapshot) reconciles the reset away. */
    {
        uint32_t snap_reset, seen_reset;

        CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
        snap_reset = f.w_rt_reset_gen;
        seen_reset = f.rt_seen_reset_gen;
        CHECK(snap_reset == f.rt_reset_gen);
        CHECK(seen_reset == snap_reset);
        f.rt_reset_gen = snap_reset + 1u; /* post-snapshot abort */
        wr32(payload, 0xA272u);
        wr16(payload + 4, 16u);
        wr16(payload + 6, 0u);
        CHECK(wpu_rt_fast_exec(&f, WPU_S1F_OP_RT_LOAD_BEGIN, payload,
                               6) == WPU_S1F_ERR_OK);
        CHECK(f.rt_load_active == 1u);
        CHECK(f.rt_seen_reset_gen == seen_reset); /* not swallowed */
        CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_ABORT, NULL, 0, NULL, NULL,
                     NULL) == WPU_S1F_ERR_OK);
        CHECK(f.rt_seen_reset_gen == snap_reset + 1u);
        CHECK(f.rt_load_active == 0u);
        code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                           (const uint8_t *)"AAAA", 4, &result, NULL,
                           NULL);
        CHECK(code == WPU_RT_ERR_NO_MODULE);
    }

    /* FW-02a: EXEC_CHUNK after a reset-aborted EXEC_BEGIN fails
     * BAD_STATE (session reconciled away), never a bad slot index. */
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC_BEGIN, 0xA270u, 4, 0,
                       NULL, 0, &result, NULL, NULL);
    CHECK(code == WPU_S1F_ERR_OK);
    rt_reset(&f);
    code = rt_cmd(&f, WPU_S1F_OP_RT_EXEC_CHUNK,
                  (const uint8_t *)"AA", 2, NULL, NULL, NULL);
    CHECK(code == WPU_RT_ERR_BAD_STATE);

    /* A2-4003 FW-09: abort_pending is the single atomic mailbox.
     * A busy CTRL.CANCEL claims ABORT_CANCEL (2) before poll and
     * publishes ERR|CANCELLED (0x2F); a pending hardware reset
     * publishes reset idle STATUS=0x00 and invalidates the module. */
    {
        CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
        wr32(payload, 0xA270u);
        wr16(payload + 4, 4u);
        wr16(payload + 6, 0u);
        memcpy(payload + 8, "AAAA", 4);
        rt_stage(&f, WPU_S1F_OP_RT_EXEC, payload, 12);
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL,
                                     WPU_S1F_CTRL_CANCEL);
        CHECK(f.abort_pending == WPU_S1F_ABORT_CANCEL);
        wpu_a2pico2_slot1_fast_poll(&f);
        drive_quiet(&f);
        CHECK(f.abort_pending == WPU_S1F_ABORT_NONE);
        CHECK(rd_status(&f) ==
              (WPU_S1F_STATUS_ERR | WPU_RT_ERR_CANCELLED));

        rt_stage(&f, WPU_S1F_OP_RT_EXEC, payload, 12);
        wpu_a2pico2_slot1_fast_irq_abort(&f);
        CHECK(f.abort_pending == WPU_S1F_ABORT_RESET);
        wpu_a2pico2_slot1_fast_poll(&f);
        drive_quiet(&f);
        CHECK(f.abort_pending == WPU_S1F_ABORT_NONE);
        CHECK(rd_status(&f) == 0u);
        code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                           (const uint8_t *)"AAAA", 4, &result, NULL,
                           NULL);
        CHECK(code == WPU_RT_ERR_NO_MODULE);
    }

    /* A2-4003 FW-08: 2-bank handoff isolation. Job 1's snapshot
     * lives in its bank slot; an abort after handoff, before
     * pickup, is not swallowed by Job 1 (pickup copies bank_a).
     * Job 2 on the other bank snapshots the bump into bank_b
     * without touching bank_a or the private copy until pickup,
     * then reconciles the reset exactly once. */
    {
        uint8_t bank_a, bank_b;
        uint32_t snap_a;

        CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
        wr32(payload, 0xA270u);
        wr16(payload + 4, 4u);
        wr16(payload + 6, 0u);
        memcpy(payload + 8, "AAAA", 4);
        rt_stage(&f, WPU_S1F_OP_RT_EXEC, payload, 12);
        bank_a = f.pending_bank;
        snap_a = f.bank_rt_reset_gen[bank_a];
        CHECK(snap_a == f.rt_reset_gen);
        f.rt_reset_gen = snap_a + 1u; /* abort after handoff */
        (void)wpu_a2pico2_slot1_fast_worker_step(
            &f, WPU_RT_WORKER_QUANTUM);
        CHECK(f.w_rt_reset_gen == snap_a); /* copied at pickup */
        CHECK(f.rt_seen_reset_gen == snap_a); /* bump not swallowed */
        wpu_a2pico2_slot1_fast_poll(&f);
        CHECK(rd_status(&f) == WPU_S1F_STATUS_DONE);

        rt_stage(&f, WPU_S1F_OP_RT_EXEC, payload, 12);
        bank_b = f.pending_bank;
        CHECK(bank_b != bank_a);
        CHECK(f.bank_rt_reset_gen[bank_b] == snap_a + 1u);
        CHECK(f.bank_rt_reset_gen[bank_a] == snap_a);
        CHECK(f.w_rt_reset_gen == snap_a); /* still Job 1's copy */
        drive_quiet(&f);
        CHECK(f.w_rt_reset_gen == snap_a + 1u); /* copied at pickup */
        CHECK(f.rt_seen_reset_gen == snap_a + 1u);
        CHECK(rd_status(&f) ==
              (WPU_S1F_STATUS_ERR | WPU_RT_ERR_NO_MODULE));
    }
}

/* --- A2-4161 (GH #104 Slice 2): SD cache RT_LOAD_CACHED ------------- */

typedef struct {
    int present;
    int read_only;
    int io_error;
    int force_size;
    int has_file;
    char path[WPU_SD_PATH_MAX];
    uint8_t data[WPU_SD_MAX_IMAGE_BYTES];
    size_t len;
    unsigned present_calls;
    unsigned read_calls;
    unsigned write_calls;
} rt_fake_sd_t;

static void rt_fake_init(rt_fake_sd_t *s)
{
    memset(s, 0, sizeof *s);
    s->present = 1;
}

static int rt_fake_is_present(void *ctx)
{
    rt_fake_sd_t *s = (rt_fake_sd_t *)ctx;
    s->present_calls++;
    return s->present;
}

static int rt_fake_read_file(void *ctx, const char *path, uint8_t *buf,
                             size_t cap, size_t *out_len)
{
    rt_fake_sd_t *s = (rt_fake_sd_t *)ctx;
    s->read_calls++;
    if (s->io_error)
        return WPU_SD_ERR_IO;
    if (s->force_size) {
        if (out_len != NULL)
            *out_len = cap + 1u;
        return WPU_SD_ERR_SIZE;
    }
    if (!s->has_file || strcmp(s->path, path) != 0)
        return WPU_SD_ERR_MISS;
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

static int rt_fake_write_file(void *ctx, const char *path,
                              const uint8_t *data, size_t len)
{
    rt_fake_sd_t *s = (rt_fake_sd_t *)ctx;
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

static const wpu_sd_store_ops_t RT_FAKE_SD_OPS = {
    NULL, rt_fake_is_present, rt_fake_read_file, rt_fake_write_file
};

static void rt_fake_set_file_sha(rt_fake_sd_t *s, uint32_t module_id,
                                 const uint8_t sha[WPU_SD_SHA256_BYTES],
                                 const uint8_t *data, size_t len)
{
    char path[WPU_SD_PATH_MAX];

    CHECK(wpu_sd_format_path(module_id, sha, path, sizeof path) ==
          WPU_SD_OK);
    CHECK(len <= sizeof s->data);
    CHECK(strlen(path) < sizeof s->path);
    memset(s->path, 0, sizeof s->path);
    memcpy(s->path, path, strlen(path) + 1u);
    memcpy(s->data, data, len);
    s->len = len;
    s->has_file = 1;
}

static void rt_fake_set_file(rt_fake_sd_t *s, uint32_t module_id,
                             const uint8_t *image, size_t len)
{
    uint8_t sha[WPU_SD_SHA256_BYTES];

    wpu_s1f_sha256(image, (uint16_t)len, sha);
    rt_fake_set_file_sha(s, module_id, sha, image, len);
}

static void rt_build_frame(uint32_t module_id, const uint8_t *image,
                           size_t len, uint8_t frame[WPU_SD_REQUEST_BYTES])
{
    wpu_sd_rt_load_cached_t req;

    memset(&req, 0, sizeof req);
    req.module_id = module_id;
    req.version = WPU_VERSION;
    wpu_s1f_sha256(image, (uint16_t)len, req.expected_sha256);
    CHECK(wpu_sd_encode_request(&req, frame) == WPU_SD_REQUEST_BYTES);
}

static size_t build_raw_module(uint8_t *out, uint32_t module_id,
                               const uint8_t *code, size_t code_len)
{
    memset(out, 0, WPU_HEADER_LEN + code_len);
    wr32(out + 0, WPU_MAGIC);
    wr16(out + 4, (uint16_t)WPU_VERSION);
    wr16(out + 6, (uint16_t)WPU_HEADER_LEN);
    wr32(out + 8, module_id);
    wr32(out + 12, (uint32_t)code_len);
    wr32(out + 16, 16u);
    wr32(out + 20, 8u);
    wr32(out + 24, 100u);
    wr32(out + 28, 0u);
    wr32(out + 32, 0u);
    wr32(out + 36, wpu_crc32(code, code_len));
    wr32(out + 40, 0u);
    wr32(out + 44, 0u);
    memcpy(out + WPU_HEADER_LEN, code, code_len);
    return WPU_HEADER_LEN + code_len;
}

static void test_sd_cache_caps_and_hit(void)
{
    static wpu_a2pico2_slot1_fast_t f, f2;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    static uint8_t data[1000];
    static rt_fake_sd_t store;
    wpu_sd_store_ops_t ops;
    uint8_t frame[WPU_SD_REQUEST_BYTES];
    uint8_t out[8], out2[8];
    uint16_t img_len, out_len = 0, out_len2 = 0;
    uint32_t result = 0, result2 = 0, expect;
    uint8_t code;
    unsigned calls;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) == 0u);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    rt_build_frame(0xA270u, img, img_len, frame);
    rt_fake_init(&store);
    store.present = 0;
    rt_fake_set_file(&store, 0xA270u, img, img_len);
    ops = RT_FAKE_SD_OPS;
    ops.ctx = &store;
    wpu_rt_fast_attach_sd(&f, &ops);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) == 0u);
    /* Core-1 CAPS read uses cached presence: zero is_present calls. */
    calls = store.present_calls;
    (void)wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS);
    CHECK(store.present_calls == calls);
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_CACHE_NO_CARD);
    CHECK(result == (uint32_t)WPU_SD_ERR_NO_CARD);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, NULL,
                      NULL) == WPU_RT_ERR_NO_MODULE);
    store.present = 1;
    CHECK(wpu_rt_fast_sd_present_refresh(&f) == 1);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) != 0u);
    wpu_rt_fast_attach_sd(&f, NULL);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) == 0u);
    wpu_rt_fast_attach_sd(&f, &ops);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) != 0u);
    calls = store.read_calls;
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(store.read_calls == calls + 1u);
    memset(data, 'x', sizeof data);
    memcpy(data + 10, "WPU-RT1", 7);
    memcpy(data + 500, "WPU-RT1", 7);
    memcpy(data + 993, "WPU-RT1", 7);
    expect = count_overlapping(data, sizeof data,
                               (const uint8_t *)"WPU-RT1", 7);
    CHECK(expect == 3u);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       data, (uint16_t)sizeof data, &result, out,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result == expect && out_len == 4u);
    CHECK(((uint32_t)out[0] | ((uint32_t)out[1] << 8) |
           ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24)) ==
          expect);
    /* Bit-exact vs the existing $C090 streaming load path. */
    wpu_a2pico2_slot1_fast_reset(&f2);
    rt_reset(&f2);
    CHECK(rt_load(&f2, img, img_len, 0xA270u, 512u) == WPU_S1F_ERR_OK);
    code = rt_exec_hdr(&f2, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       data, (uint16_t)sizeof data, &result2, out2,
                       &out_len2);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(result2 == result && out_len2 == out_len);
    CHECK(memcmp(out, out2, out_len) == 0);
    wpu_rt_fast_attach_sd(&f, NULL);
}

static void test_sd_cache_errors_preserve_state(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    static uint8_t bad[WPU_RT_MAX_MODULE_BYTES];
    static uint8_t corrupt[WPU_RT_MAX_MODULE_BYTES];
    static rt_fake_sd_t store;
    static const uint8_t bad_code[] = {0xffu};
    wpu_sd_store_ops_t ops;
    uint8_t frame[48], sha[WPU_SD_SHA256_BYTES];
    uint8_t out[8];
    uint16_t img_len, bad_len, out_len = 0;
    uint32_t result = 0;
    uint8_t code;
    int i;

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);
    rt_fake_init(&store);
    store.present = 1;
    ops = RT_FAKE_SD_OPS;
    ops.ctx = &store;
    wpu_rt_fast_attach_sd(&f, &ops);
    rt_build_frame(0xA270u, img, img_len, frame);

    /* Cache miss: explicit MISS, armed module untouched. */
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_CACHE_MISS);
    CHECK(result == (uint32_t)WPU_SD_ERR_MISS);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);

    /* Absent card: explicit NO_CARD, armed module untouched. */
    store.present = 0;
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_CACHE_NO_CARD);
    CHECK(result == (uint32_t)WPU_SD_ERR_NO_CARD);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);

    /* Detached store: explicit NO_CARD, CAPS bit clear, armed ok. */
    store.present = 1;
    wpu_rt_fast_attach_sd(&f, NULL);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) == 0u);
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_CACHE_NO_CARD);
    CHECK(result == (uint32_t)WPU_SD_ERR_NO_CARD);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);
    wpu_rt_fast_attach_sd(&f, &ops);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) != 0u);

    /* Backend I/O error: explicit CACHE_IO, armed module untouched. */
    rt_fake_set_file(&store, 0xA270u, img, img_len);
    store.io_error = 1;
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_CACHE_IO);
    CHECK(result == (uint32_t)WPU_SD_ERR_IO);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);
    store.io_error = 0;

    /* Oversized image: explicit CACHE_SIZE, armed module untouched. */
    store.force_size = 1;
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_CACHE_SIZE);
    CHECK(result == (uint32_t)WPU_SD_ERR_SIZE);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);
    store.force_size = 0;

    /* 1-bit corrupt blob under the expected digest path: HASH. */
    store.present = 1;
    memcpy(corrupt, img, img_len);
    corrupt[img_len - 1u] ^= 0x01u;
    wpu_s1f_sha256(img, img_len, sha);
    rt_fake_set_file_sha(&store, 0xA270u, sha, corrupt, img_len);
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_CACHE_HASH);
    CHECK(result == (uint32_t)WPU_SD_ERR_HASH);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);

    /* Structurally valid hash but verifier-rejected bytecode: VERIFY. */
    bad_len = (uint16_t)build_raw_module(bad, 0xA270u, bad_code,
                                         sizeof bad_code);
    CHECK(wpu_verify(bad, bad_len) != WPU_OK);
    rt_build_frame(0xA270u, bad, bad_len, frame);
    rt_fake_set_file(&store, 0xA270u, bad, bad_len);
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_VERIFY);
    CHECK(result == (uint32_t)WPU_SD_ERR_VERIFY);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);

    /* Malformed frame lengths: BAD_PAYLOAD, active module untouched. */
    for (i = 0; i < 3; i++) {
        uint16_t flen = (i == 0) ? 39u : ((i == 1) ? 41u : 0u);
        code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame, flen,
                      &result, NULL, NULL);
        CHECK(code == WPU_RT_ERR_BAD_PAYLOAD);
        CHECK(result == (uint32_t)WPU_SD_ERR_PARAM);
        CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                          (const uint8_t *)"WPU-RT1", 7, &result, out,
                          &out_len) == WPU_S1F_ERR_OK && result == 1u);
    }

    /* RT_LOAD_CACHED during an active $C090 load session: BAD_STATE,
     * staging contents and load progress untouched. */
    {
        uint8_t lhdr[6];
        uint8_t staged[16];

        rt_build_frame(0xA270u, img, img_len, frame);
        wr32(lhdr, 0xA270u);
        wr16(lhdr + 4, img_len);
        CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_BEGIN, lhdr, 6, NULL, NULL,
                     NULL) == WPU_S1F_ERR_OK);
        CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CHUNK, img, 16, NULL, NULL,
                     NULL) == WPU_S1F_ERR_OK);
        memcpy(staged, f.rt_load_image, sizeof staged);
        CHECK(f.rt_load_active == 1u && f.rt_load_received == 16u);
        result = 0xDEADBEEFu;
        code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                      WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
        CHECK(code == WPU_RT_ERR_BAD_STATE);
        CHECK(result == 0u);
        CHECK(f.rt_load_active == 1u && f.rt_load_received == 16u);
        CHECK(memcmp(f.rt_load_image, staged, sizeof staged) == 0);
        CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CHUNK, img + 16,
                     (uint16_t)(img_len - 16u), NULL, NULL,
                     NULL) == WPU_S1F_ERR_OK);
        CHECK(rt_cmd(&f, WPU_S1F_OP_RT_LOAD_END, NULL, 0, &result, NULL,
                     NULL) == WPU_S1F_ERR_OK);
        CHECK(result == 0u);
        CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                          (const uint8_t *)"WPU-RT1", 7, &result, out,
                          &out_len) == WPU_S1F_ERR_OK && result == 1u);
    }

    /* RT_LOAD_CACHED during an active EXEC session: BAD_STATE. */
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC_BEGIN, 0xA270u, 4, 0,
                      NULL, 0, &result, NULL, NULL) == WPU_S1F_ERR_OK);
    result = 0xDEADBEEFu;
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_RT_ERR_BAD_STATE);
    CHECK(result == 0u);
    CHECK(rt_cmd(&f, WPU_S1F_OP_RT_CANCEL, NULL, 0, NULL, NULL,
                 NULL) == WPU_S1F_ERR_OK);

    /* Transparent $C090 streaming fallback after all cache errors. */
    CHECK(rt_load(&f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    CHECK(rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                      (const uint8_t *)"WPU-RT1", 7, &result, out,
                      &out_len) == WPU_S1F_ERR_OK && result == 1u);
    wpu_rt_fast_attach_sd(&f, NULL);
}

static void test_sd_cache_write_through(void)
{
    static wpu_a2pico2_slot1_fast_t f, f2, f3;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    static rt_fake_sd_t store, ro_store, absent_store;
    wpu_sd_store_ops_t ops, ro_ops, absent_ops;
    uint8_t frame[WPU_SD_REQUEST_BYTES], out[8];
    uint16_t img_len, out_len = 0;
    uint32_t result = 0;
    uint8_t code;
    unsigned reads;
    wpu_sd_rt_load_cached_t req;
    char path[WPU_SD_PATH_MAX];

    wpu_a2pico2_slot1_fast_reset(&f);
    rt_reset(&f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    rt_build_frame(0xA270u, img, img_len, frame);
    memset(&req, 0, sizeof req);
    req.module_id = 0xA270u;
    req.version = WPU_VERSION;
    wpu_s1f_sha256(img, img_len, req.expected_sha256);
    CHECK(wpu_sd_format_path(0xA270u, req.expected_sha256, path,
                             sizeof path) == WPU_SD_OK);

    /* Writable store: $C090 stream load populates the cache. */
    rt_fake_init(&store);
    store.present = 1;
    ops = RT_FAKE_SD_OPS;
    ops.ctx = &store;
    wpu_rt_fast_attach_sd(&f, &ops);
    CHECK(rt_load(&f, img, img_len, 0xA270u, 512u) == WPU_S1F_ERR_OK);
    CHECK(store.write_calls == 1u);
    CHECK(store.has_file == 1 && strcmp(store.path, path) == 0);
    CHECK(store.len == img_len &&
          memcmp(store.data, img, img_len) == 0);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) != 0u);
    /* Subsequent RT_LOAD_CACHED hits the cache without re-streaming. */
    reads = store.read_calls;
    code = rt_cmd(&f, WPU_S1F_OP_RT_LOAD_CACHED, frame,
                  WPU_SD_REQUEST_BYTES, &result, NULL, NULL);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(store.read_calls == reads + 1u);
    code = rt_exec_hdr(&f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"WPU-RT1", 7, &result, out,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK && result == 1u && out_len == 4u);
    CHECK(out[0] == 1u);

    /* Read-only store: stream load still succeeds (write ignored). */
    wpu_a2pico2_slot1_fast_reset(&f2);
    rt_reset(&f2);
    rt_fake_init(&ro_store);
    ro_store.present = 1;
    ro_store.read_only = 1;
    ro_ops = RT_FAKE_SD_OPS;
    ro_ops.ctx = &ro_store;
    wpu_rt_fast_attach_sd(&f2, &ro_ops);
    CHECK(rt_load(&f2, img, img_len, 0xA270u, 512u) == WPU_S1F_ERR_OK);
    CHECK(ro_store.write_calls == 1u && ro_store.has_file == 0);
    code = rt_exec_hdr(&f2, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"WPU-RT1", 7, &result, out,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK && result == 1u && out_len == 4u);

    /* Absent card: stream load succeeds, write_file never called. */
    wpu_a2pico2_slot1_fast_reset(&f3);
    rt_reset(&f3);
    rt_fake_init(&absent_store);
    absent_store.present = 0;
    absent_ops = RT_FAKE_SD_OPS;
    absent_ops.ctx = &absent_store;
    wpu_rt_fast_attach_sd(&f3, &absent_ops);
    CHECK((wpu_a2pico2_slot1_fast_read(&f3, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_SD_CACHE) == 0u);
    CHECK(rt_load(&f3, img, img_len, 0xA270u, 512u) == WPU_S1F_ERR_OK);
    CHECK(absent_store.write_calls == 0u);
    code = rt_exec_hdr(&f3, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"WPU-RT1", 7, &result, out,
                       &out_len);
    CHECK(code == WPU_S1F_ERR_OK && result == 1u && out_len == 4u);
    wpu_rt_fast_attach_sd(&f, NULL);
    wpu_rt_fast_attach_sd(&f2, NULL);
    wpu_rt_fast_attach_sd(&f3, NULL);
}


/* --- A2-4180 (GH #102 Slice 2): persistent resource handles --------- */
static wpu_a2pico2_slot1_fast_t res_f;

static uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t res_alloc_cmd(wpu_a2pico2_slot1_fast_t *f, uint32_t owner,
                             uint32_t size, uint32_t kind,
                             uint32_t *result)
{
    uint8_t p[12];
    uint32_t r = 0;
    uint8_t code;

    wr32(p, owner);
    wr32(p + 4, size);
    wr32(p + 8, kind);
    code = rt_cmd(f, WPU_S1F_OP_RES_ALLOC, p, 12, &r, NULL, NULL);
    if (result != NULL)
        *result = r;
    return code;
}

static uint8_t res_write_cmd(wpu_a2pico2_slot1_fast_t *f, uint32_t owner,
                             uint32_t handle, uint32_t off,
                             const uint8_t *data, uint16_t n,
                             uint32_t *result)
{
    uint8_t p[WPU_S1F_MAX_INPUT];
    uint32_t r = 0;
    uint8_t code;

    if ((uint32_t)n + 12u > WPU_S1F_MAX_INPUT)
        return 0xFFu;
    wr32(p, owner);
    wr32(p + 4, handle);
    wr32(p + 8, off);
    if (n > 0u)
        memcpy(p + 12, data, n);
    code = rt_cmd(f, WPU_S1F_OP_RES_WRITE, p, (uint16_t)(12u + n),
                  &r, NULL, NULL);
    if (result != NULL)
        *result = r;
    return code;
}

static uint8_t res_read_cmd(wpu_a2pico2_slot1_fast_t *f, uint32_t owner,
                            uint32_t handle, uint32_t off, uint32_t len,
                            uint8_t *out, uint16_t *out_len,
                            uint32_t *result)
{
    uint8_t p[16];
    uint32_t r = 0;
    uint16_t ol = 0;
    uint8_t code;

    wr32(p, owner);
    wr32(p + 4, handle);
    wr32(p + 8, off);
    wr32(p + 12, len);
    code = rt_cmd(f, WPU_S1F_OP_RES_READ, p, 16, &r, out, &ol);
    if (result != NULL)
        *result = r;
    if (out_len != NULL)
        *out_len = ol;
    return code;
}

static uint8_t res_free_cmd(wpu_a2pico2_slot1_fast_t *f, uint32_t owner,
                            uint32_t handle, uint32_t *result)
{
    uint8_t p[8];
    uint32_t r = 0;
    uint8_t code;

    wr32(p, owner);
    wr32(p + 4, handle);
    code = rt_cmd(f, WPU_S1F_OP_RES_FREE, p, 8, &r, NULL, NULL);
    if (result != NULL)
        *result = r;
    return code;
}

static uint8_t res_reap_cmd(wpu_a2pico2_slot1_fast_t *f, uint32_t owner,
                            uint8_t out[8], uint16_t *out_len,
                            uint32_t *result)
{
    uint8_t p[4];
    uint32_t r = 0;
    uint16_t ol = 0;
    uint8_t code;

    wr32(p, owner);
    code = rt_cmd(f, WPU_S1F_OP_RES_REAP, p, 4, &r, out, &ol);
    if (out_len != NULL)
        *out_len = ol;
    if (result != NULL)
        *result = r;
    return code;
}

static uint8_t res_cancel_cmd(wpu_a2pico2_slot1_fast_t *f, uint32_t owner,
                              uint32_t *result)
{
    uint8_t p[4];
    uint32_t r = 0;
    uint8_t code;

    wr32(p, owner);
    code = rt_cmd(f, WPU_S1F_OP_RES_CANCEL, p, 4, &r, NULL, NULL);
    if (result != NULL)
        *result = r;
    return code;
}

static uint8_t res_info_cmd(wpu_a2pico2_slot1_fast_t *f, uint32_t owner,
                            uint32_t words[8], uint16_t *out_len,
                            uint32_t *result)
{
    uint8_t p[4], out[32];
    uint32_t r = 0;
    uint16_t ol = 0;
    uint8_t code;
    unsigned i;

    wr32(p, owner);
    code = rt_cmd(f, WPU_S1F_OP_RES_INFO, p, 4, &r, out, &ol);
    if (out_len != NULL)
        *out_len = ol;
    if (result != NULL)
        *result = r;
    for (i = 0; i < 8u; i++)
        words[i] = (code == WPU_S1F_ERR_OK && ol == 32u)
                       ? rd32_le(out + 4u * i)
                       : 0u;
    return code;
}

static int res_pool_all_zero(const wpu_a2pico2_slot1_fast_t *f)
{
    const volatile uint8_t *p = f->res_pool;
    uint32_t i;

    for (i = 0; i < WPU_RT_RES_POOL_BYTES; i++) {
        if (p[i] != 0u)
            return 0;
    }
    return 1;
}

static void test_res_caps_and_roundtrip(void)
{
    wpu_a2pico2_slot1_fast_t *f = &res_f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    static uint8_t data[64], expect[64];
    static uint8_t out[WPU_RT_MAX_OUTPUT_BYTES];
    uint16_t img_len, ol = 0;
    uint32_t result = 0, handle, words[8];
    uint8_t code;
    uint32_t i;
    int all_zero;

    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    CHECK(wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_CAPS) ==
          WPU_S1F_CAPS_RUNTIME);
    CHECK((wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_CAPS) &
           WPU_S1F_CAP_RES_HANDLES) != 0u);

    /* Global RES_INFO before any allocation. */
    code = res_info_cmd(f, 0u, words, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(ol == 32u && result == 32u);
    CHECK(words[0] == f->res_store.epoch && words[0] >= 1u);
    CHECK(words[1] == 0u);
    CHECK(words[2] == 0u);
    CHECK(words[3] == WPU_RT_RES_POOL_BYTES);
    CHECK(words[4] == 0u);
    CHECK(words[5] == 0u);
    CHECK(words[6] == 0u);
    CHECK(words[7] == 0u);

    /* Persistent pool and VM scratch arena are disjoint. */
    CHECK((uintptr_t)f->res_pool + sizeof f->res_pool <=
              (uintptr_t)f->rt_arena ||
          (uintptr_t)f->rt_arena + sizeof f->rt_arena <=
              (uintptr_t)f->res_pool);

    /* ALLOC -> multi-chunk WRITE -> RT_EXEC -> READ. */
    code = res_alloc_cmd(f, 0x11u, 64u, 0x4D455348u, &result);
    CHECK(code == WPU_S1F_ERR_OK);
    handle = result;
    CHECK(handle != 0u);
    CHECK(WPU_RES_HANDLE_EPOCH(handle) == f->res_store.epoch);
    for (i = 0; i < 64u; i++) {
        data[i] = (uint8_t)(i * 37u + 11u);
        expect[i] = data[i];
    }
    code = res_write_cmd(f, 0x11u, handle, 0u, data, 16u, &result);
    CHECK(code == WPU_S1F_ERR_OK && result == 16u);
    code = res_write_cmd(f, 0x11u, handle, 16u, data + 16, 32u, &result);
    CHECK(code == WPU_S1F_ERR_OK && result == 32u);
    code = res_write_cmd(f, 0x11u, handle, 48u, data + 48, 16u, &result);
    CHECK(code == WPU_S1F_ERR_OK && result == 16u);
    code = res_info_cmd(f, 0x11u, words, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK && ol == 32u);
    CHECK(words[1] == 1u && words[2] == 64u);
    CHECK(words[4] == 1u && words[5] == 0x11u);
    CHECK(words[6] == 1u && words[7] == 64u);
    /* Absent owner query succeeds with zero owner counters. */
    code = res_info_cmd(f, 0x99u, words, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK && ol == 32u);
    CHECK(words[5] == 0x99u && words[6] == 0u && words[7] == 0u);
    CHECK(words[1] == 1u && words[2] == 64u);

    /* Load a VM module, poison the scratch arena, and prove the next
     * RT_EXEC_BEGIN re-clears it while the store stays intact. */
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    CHECK(rt_load(f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    for (i = 0; i < 64u; i++)
        f->rt_arena[i] = 0xA5u;
    CHECK(rt_exec_hdr(f, WPU_S1F_OP_RT_EXEC_BEGIN, 0xA270u, 4, 0,
                      NULL, 0, &result, NULL, NULL) == WPU_S1F_ERR_OK);
    all_zero = 1;
    for (i = 0; i < 8192u; i++) {
        if (f->rt_arena[i] != 0u) {
            all_zero = 0;
            break;
        }
    }
    CHECK(all_zero);
    code = res_read_cmd(f, 0x11u, handle, 0u, 64u, out, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK && ol == 64u && result == 64u);
    CHECK(memcmp(out, expect, 64u) == 0);
    code = rt_cmd(f, WPU_S1F_OP_RT_EXEC_CHUNK,
                  (const uint8_t *)"xxWPU-RT1yy", 11u, &result, NULL,
                  &ol);
    CHECK(code == WPU_S1F_ERR_OK);
    code = rt_cmd(f, WPU_S1F_OP_RT_EXEC_END, NULL, 0, &result, out, &ol);
    CHECK(code == WPU_S1F_ERR_OK && result == 1u);
    code = rt_exec_hdr(f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"WPU-RT1/WPU-RT1", 15u, &result,
                       out, &ol);
    CHECK(code == WPU_S1F_ERR_OK && result == 2u);
    /* Persistent bytes unchanged by both VM invocations. */
    code = res_read_cmd(f, 0x11u, handle, 0u, 16u, out, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK && ol == 16u && result == 16u);
    CHECK(memcmp(out, expect, 16u) == 0);
    code = res_read_cmd(f, 0x11u, handle, 16u, 48u, out, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK && ol == 48u && result == 48u);
    CHECK(memcmp(out, expect + 16, 48u) == 0);
    CHECK(wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_FIFO) == 0u);
    /* Zero-length read at EOF is legal; past EOF fails BOUNDS. */
    code = res_read_cmd(f, 0x11u, handle, 64u, 0u, out, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK && ol == 0u && result == 0u);
    code = res_read_cmd(f, 0x11u, handle, 65u, 0u, out, &ol, &result);
    CHECK(code == WPU_RT_ERR_RES_BOUNDS &&
          result == (uint32_t)WPU_RES_ERR_RANGE);
    /* Free reclaims mapping; stale handle rejected; pool scrubbed. */
    code = res_free_cmd(f, 0x11u, handle, &result);
    CHECK(code == WPU_S1F_ERR_OK && result == 0u);
    code = res_read_cmd(f, 0x11u, handle, 0u, 4u, out, &ol, &result);
    CHECK(code == WPU_RT_ERR_RES_STALE && ol == 0u &&
          result == (uint32_t)WPU_RES_ERR_STALE);
    code = res_info_cmd(f, 0u, words, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK);
    CHECK(words[1] == 0u && words[2] == 0u && words[4] == 0u);
    CHECK(res_pool_all_zero(f));
}

static void test_res_stale_and_reset(void)
{
    wpu_a2pico2_slot1_fast_t *f = &res_f;
    static uint8_t data[48];
    uint8_t out[16], out8[8];
    uint16_t ol = 0;
    uint32_t result = 0, h1, h2, h3, h4, h5, h6, words[8];
    uint32_t epoch0;
    uint8_t code;
    uint32_t i;

    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);

    /* FREE invalidates a handle permanently. */
    CHECK(res_alloc_cmd(f, 0x21u, 32u, 0u, &h1) == WPU_S1F_ERR_OK);
    CHECK(h1 != 0u);
    CHECK(res_write_cmd(f, 0x21u, h1, 0u,
                        (const uint8_t *)"ABCD", 4u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(res_free_cmd(f, 0x21u, h1, &result) == WPU_S1F_ERR_OK);
    CHECK(result == 0u);
    CHECK(res_free_cmd(f, 0x21u, h1, &result) == WPU_RT_ERR_RES_STALE);
    CHECK(result == (uint32_t)WPU_RES_ERR_STALE);
    CHECK(res_read_cmd(f, 0x21u, h1, 0u, 4u, out, &ol, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(ol == 0u && result == (uint32_t)WPU_RES_ERR_STALE);
    CHECK(res_write_cmd(f, 0x21u, h1, 0u,
                        (const uint8_t *)"EFGH", 4u, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(result == (uint32_t)WPU_RES_ERR_STALE);

    /* REAP invalidates every handle of the owner. */
    CHECK(res_alloc_cmd(f, 0x21u, 32u, 0u, &h2) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x21u, 32u, 0u, &h3) == WPU_S1F_ERR_OK);
    CHECK(res_reap_cmd(f, 0x21u, out8, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(ol == 8u);
    CHECK(rd32_le(out8) == 2u && rd32_le(out8 + 4) == 64u);
    CHECK(result == ((2u << 16) | 64u));
    CHECK(res_read_cmd(f, 0x21u, h2, 0u, 4u, out, &ol, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(result == (uint32_t)WPU_RES_ERR_STALE);
    CHECK(res_write_cmd(f, 0x21u, h3, 0u,
                        (const uint8_t *)"x", 1u, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(res_free_cmd(f, 0x21u, h2, &result) == WPU_RT_ERR_RES_STALE);

    /* CTRL.RESET bumps epoch, scrubs the whole pool, and stales handles. */
    CHECK(res_alloc_cmd(f, 0x21u, 48u, 0u, &h4) == WPU_S1F_ERR_OK);
    for (i = 0; i < 48u; i++)
        data[i] = (uint8_t)(0x40u + i);
    CHECK(res_write_cmd(f, 0x21u, h4, 0u, data, 48u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(data[0] == 0x40u);
    CHECK(res_read_cmd(f, 0x21u, h4, 0u, 16u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, data, 16u) == 0);
    epoch0 = f->res_store.epoch;
    rt_reset(f);
    code = res_info_cmd(f, 0u, words, &ol, &result);
    CHECK(code == WPU_S1F_ERR_OK && ol == 32u);
    CHECK(words[0] == ((epoch0 >= WPU_RES_EPOCH_MASK) ? 1u
                                                        : epoch0 + 1u));
    CHECK(words[1] == 0u && words[2] == 0u && words[4] == 0u);
    CHECK(res_pool_all_zero(f));
    CHECK(res_read_cmd(f, 0x21u, h4, 0u, 16u, out, &ol, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(result == (uint32_t)WPU_RES_ERR_STALE);
    CHECK(res_write_cmd(f, 0x21u, h4, 0u, data, 4u, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(res_free_cmd(f, 0x21u, h4, &result) == WPU_RT_ERR_RES_STALE);
    CHECK(res_alloc_cmd(f, 0x21u, 8u, 0u, &h5) == WPU_S1F_ERR_OK);
    CHECK(WPU_RES_HANDLE_EPOCH(h5) == words[0]);

    /* Full struct reset preserves the epoch across re-init. */
    CHECK(res_write_cmd(f, 0x21u, h5, 0u,
                        (const uint8_t *)"WXYZ", 4u, &result) ==
          WPU_S1F_ERR_OK);
    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    CHECK(res_read_cmd(f, 0x21u, h5, 0u, 4u, out, &ol, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(result == (uint32_t)WPU_RES_ERR_STALE);
    CHECK(res_alloc_cmd(f, 0x21u, 8u, 0u, &h6) == WPU_S1F_ERR_OK);
    CHECK(h6 != 0u && h6 != h5);
    CHECK(res_write_cmd(f, 0x21u, h6, 0u,
                        (const uint8_t *)"NEW!", 4u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(res_read_cmd(f, 0x21u, h6, 0u, 4u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, "NEW!", 4u) == 0);
}

static void test_res_owner_isolation(void)
{
    wpu_a2pico2_slot1_fast_t *f = &res_f;
    static const uint8_t a_data[16] = {
        'O', 'W', 'N', 'E', 'R', '-', 'A', '-',
        'D', 'A', 'T', 'A', '-', '1', '2', '3'
    };
    static const uint8_t b_data[8] = {
        'B', 'B', 'B', 'B', 'B', 'B', 'B', 'B'
    };
    uint8_t out[16], out8[8];
    uint16_t ol = 0;
    uint32_t result = 0, hA, hB;

    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    CHECK(res_alloc_cmd(f, 0x31u, 16u, 0u, &hA) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x32u, 8u, 0u, &hB) == WPU_S1F_ERR_OK);
    CHECK(res_write_cmd(f, 0x31u, hA, 0u, a_data, 16u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(res_write_cmd(f, 0x32u, hB, 0u, b_data, 8u, &result) ==
          WPU_S1F_ERR_OK);

    /* Cross-owner WRITE/READ/FREE fail OWNER and touch nothing. */
    CHECK(res_write_cmd(f, 0x32u, hA, 0u,
                        (const uint8_t *)"XXXXXXXX", 8u, &result) ==
          WPU_RT_ERR_RES_OWNER);
    CHECK(result == (uint32_t)WPU_RES_ERR_OWNER);
    CHECK(res_read_cmd(f, 0x32u, hA, 0u, 16u, out, &ol, &result) ==
          WPU_RT_ERR_RES_OWNER);
    CHECK(ol == 0u && result == (uint32_t)WPU_RES_ERR_OWNER);
    CHECK(res_free_cmd(f, 0x32u, hA, &result) == WPU_RT_ERR_RES_OWNER);
    CHECK(result == (uint32_t)WPU_RES_ERR_OWNER);
    CHECK(res_read_cmd(f, 0x31u, hA, 0u, 16u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(ol == 16u && memcmp(out, a_data, 16u) == 0);
    CHECK(res_read_cmd(f, 0x32u, hB, 0u, 8u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(ol == 8u && memcmp(out, b_data, 8u) == 0);

    /* Stale is classified before owner mismatch. */
    CHECK(res_free_cmd(f, 0x31u, hA, &result) == WPU_S1F_ERR_OK);
    CHECK(res_read_cmd(f, 0x32u, hA, 0u, 4u, out, &ol, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(result == (uint32_t)WPU_RES_ERR_STALE);

    /* Unknown owner cancel -> OWNER; owner_id 0 is PARAM everywhere. */
    CHECK(res_cancel_cmd(f, 0x33u, &result) == WPU_RT_ERR_RES_OWNER);
    CHECK(result == (uint32_t)WPU_RES_ERR_OWNER);
    CHECK(res_alloc_cmd(f, 0u, 8u, 0u, &result) ==
          WPU_RT_ERR_RES_PARAM);
    CHECK(result == (uint32_t)WPU_RES_ERR_PARAM);
    CHECK(res_write_cmd(f, 0u, hB, 0u, b_data, 4u, &result) ==
          WPU_RT_ERR_RES_PARAM);
    CHECK(res_read_cmd(f, 0u, hB, 0u, 4u, out, &ol, &result) ==
          WPU_RT_ERR_RES_PARAM);
    CHECK(res_free_cmd(f, 0u, hB, &result) == WPU_RT_ERR_RES_PARAM);
    CHECK(res_reap_cmd(f, 0u, out8, &ol, &result) ==
          WPU_RT_ERR_RES_PARAM);
    CHECK(res_cancel_cmd(f, 0u, &result) == WPU_RT_ERR_RES_PARAM);
    /* hB still valid for owner 0x32. */
    CHECK(res_read_cmd(f, 0x32u, hB, 0u, 8u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, b_data, 8u) == 0);
}

static void test_res_quotas_and_bounds(void)
{
    wpu_a2pico2_slot1_fast_t *f = &res_f;
    static uint8_t pattern[16], tail[8], out[16];
    uint16_t ol = 0;
    uint32_t result = 0, h[8], h1, h2, h3, hb;
    uint32_t i;

    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    /* TOO_BIG / PARAM allocation failures. */
    CHECK(res_alloc_cmd(f, 0x41u, WPU_RT_RES_POOL_BYTES + 1u, 0u,
                        &result) == WPU_RT_ERR_RES_TOO_BIG);
    CHECK(result == (uint32_t)WPU_RES_ERR_TOO_BIG);
    CHECK(res_alloc_cmd(f, 0x41u, 0xFFFFFFFFu, 0u, &result) ==
          WPU_RT_ERR_RES_TOO_BIG);
    CHECK(result == (uint32_t)WPU_RES_ERR_TOO_BIG);
    CHECK(res_alloc_cmd(f, 0x41u, 0u, 0u, &result) ==
          WPU_RT_ERR_RES_PARAM);
    CHECK(result == (uint32_t)WPU_RES_ERR_PARAM);

    /* Per-owner handle quota (8): ninth allocation -> FULL. */
    for (i = 0; i < 8u; i++) {
        CHECK(res_alloc_cmd(f, 0x41u, 8u, i, &h[i]) == WPU_S1F_ERR_OK);
        CHECK(h[i] != 0u);
    }
    CHECK(res_alloc_cmd(f, 0x41u, 8u, 0u, &result) ==
          WPU_RT_ERR_RES_FULL);
    CHECK(result == (uint32_t)WPU_RES_ERR_FULL);
    CHECK(res_free_cmd(f, 0x41u, h[0], &result) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x41u, 8u, 0u, &h[0]) == WPU_S1F_ERR_OK);

    /* Global pool quota: two 8 KiB allocations fill the 16 KiB pool. */
    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    CHECK(res_alloc_cmd(f, 0x42u, 8192u, 0u, &h1) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x43u, 8192u, 0u, &h2) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x44u, 8u, 0u, &result) ==
          WPU_RT_ERR_RES_FULL);
    CHECK(result == (uint32_t)WPU_RES_ERR_FULL);
    CHECK(res_free_cmd(f, 0x43u, h2, &result) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x42u, 8192u, 0u, &h3) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x42u, 8u, 0u, &result) ==
          WPU_RT_ERR_RES_FULL);
    CHECK(result == (uint32_t)WPU_RES_ERR_FULL);

    /* Owner-record quota (4): fifth distinct owner -> FULL. */
    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    CHECK(res_alloc_cmd(f, 0x51u, 8u, 0u, &h1) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x52u, 8u, 0u, &h2) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x53u, 8u, 0u, &h3) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x54u, 8u, 0u, &hb) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x55u, 8u, 0u, &result) ==
          WPU_RT_ERR_RES_FULL);
    CHECK(result == (uint32_t)WPU_RES_ERR_FULL);
    CHECK(res_free_cmd(f, 0x54u, hb, &result) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x55u, 8u, 0u, &hb) == WPU_S1F_ERR_OK);

    /* Bounds checks and overflow-safe offset+len. */
    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    for (i = 0; i < 16u; i++)
        pattern[i] = (uint8_t)(0x70u + i);
    for (i = 0; i < 8u; i++)
        tail[i] = (uint8_t)(0xE0u + i);
    CHECK(res_alloc_cmd(f, 0x61u, 16u, 0u, &hb) == WPU_S1F_ERR_OK);
    CHECK(res_write_cmd(f, 0x61u, hb, 0u, pattern, 16u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(result == 16u);
    CHECK(res_write_cmd(f, 0x61u, hb, 16u, tail, 1u, &result) ==
          WPU_RT_ERR_RES_BOUNDS);
    CHECK(result == (uint32_t)WPU_RES_ERR_RANGE);
    CHECK(res_write_cmd(f, 0x61u, hb, 17u, tail, 0u, &result) ==
          WPU_RT_ERR_RES_BOUNDS);
    CHECK(res_write_cmd(f, 0x61u, hb, 10u, tail, 7u, &result) ==
          WPU_RT_ERR_RES_BOUNDS);
    CHECK(res_write_cmd(f, 0x61u, hb, 0xFFFFFFFFu, tail, 2u, &result) ==
          WPU_RT_ERR_RES_BOUNDS);
    CHECK(result == (uint32_t)WPU_RES_ERR_RANGE);
    CHECK(res_read_cmd(f, 0x61u, hb, 0u, 16u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, pattern, 16u) == 0); /* failed writes untouched */
    CHECK(res_write_cmd(f, 0x61u, hb, 8u, tail, 8u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(result == 8u);
    CHECK(res_read_cmd(f, 0x61u, hb, 0u, 16u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, pattern, 8u) == 0 && memcmp(out + 8, tail, 8u) == 0);
    CHECK(res_read_cmd(f, 0x61u, hb, 16u, 1u, out, &ol, &result) ==
          WPU_RT_ERR_RES_BOUNDS);
    CHECK(result == (uint32_t)WPU_RES_ERR_RANGE && ol == 0u);
    CHECK(res_read_cmd(f, 0x61u, hb, 0xFFFFFFFFu, 1u, out, &ol, &result) ==
          WPU_RT_ERR_RES_BOUNDS);
    CHECK(res_read_cmd(f, 0x61u, hb, 12u, 5u, out, &ol, &result) ==
          WPU_RT_ERR_RES_BOUNDS);
    CHECK(res_read_cmd(f, 0x61u, hb, 16u, 0u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(result == 0u && ol == 0u);
}

static void test_res_malformed_and_outlen_cap(void)
{
    wpu_a2pico2_slot1_fast_t *f = &res_f;
    static uint8_t big[8192];
    static uint8_t out[WPU_RT_MAX_OUTPUT_BYTES];
    uint8_t buf[20];
    uint16_t ol = 0, i;
    uint32_t result = 0, hb, hbig;

    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    CHECK(res_alloc_cmd(f, 0x71u, 16u, 0u, &hb) == WPU_S1F_ERR_OK);
    for (i = 0; i < 16u; i++)
        big[i] = (uint8_t)(0x11u + i);
    CHECK(res_write_cmd(f, 0x71u, hb, 0u, big, 16u, &result) ==
          WPU_S1F_ERR_OK);
    memset(buf, 0x5Au, sizeof buf);
    wr32(buf, 0x71u);
    wr32(buf + 4, hb);
    wr32(buf + 8, 0u);

    /* Malformed frame lengths fail PARAM; handle survives. */
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_ALLOC, buf, 11u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(result == (uint32_t)WPU_RES_ERR_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_ALLOC, buf, 13u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_ALLOC, buf, 0u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_WRITE, buf, 11u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_WRITE, buf, 0u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_READ, buf, 15u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_READ, buf, 17u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_READ, buf, 0u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_FREE, buf, 7u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_FREE, buf, 9u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_FREE, buf, 0u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_REAP, buf, 3u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_REAP, buf, 5u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_CANCEL, buf, 3u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_CANCEL, buf, 5u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_INFO, buf, 3u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(rt_cmd(f, WPU_S1F_OP_RES_INFO, buf, 5u, &result, NULL,
                 NULL) == WPU_RT_ERR_RES_PARAM);
    CHECK(res_read_cmd(f, 0x71u, hb, 0u, 16u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, big, 16u) == 0);

    /* OUTLEN cap: 8 KiB resource, 4096 B max read window. */
    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    for (i = 0; i < 8192u; i++)
        big[i] = (uint8_t)((i * 13u) + 7u);
    CHECK(res_alloc_cmd(f, 0x72u, 8192u, 0u, &hbig) == WPU_S1F_ERR_OK);
    CHECK(res_write_cmd(f, 0x72u, hbig, 0u, big, 4084u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(result == 4084u);
    CHECK(res_write_cmd(f, 0x72u, hbig, 4084u, big + 4084, 4084u,
                        &result) == WPU_S1F_ERR_OK);
    CHECK(result == 4084u);
    CHECK(res_write_cmd(f, 0x72u, hbig, 8168u, big + 8168, 24u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(result == 24u);
    CHECK(res_read_cmd(f, 0x72u, hbig, 0u,
                       WPU_RT_MAX_OUTPUT_BYTES + 1u, out, &ol, &result) ==
          WPU_RT_ERR_RES_TOO_BIG);
    CHECK(result == (uint32_t)WPU_RES_ERR_TOO_BIG && ol == 0u);
    CHECK(res_read_cmd(f, 0x72u, hbig, 0u, 0xFFFFFFFFu, out, &ol,
                       &result) == WPU_RT_ERR_RES_TOO_BIG);
    CHECK(result == (uint32_t)WPU_RES_ERR_TOO_BIG && ol == 0u);
    CHECK(res_read_cmd(f, 0x72u, hbig, 0u, 4096u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(ol == 4096u && result == 4096u);
    CHECK(memcmp(out, big, 4096u) == 0);
    CHECK(res_read_cmd(f, 0x72u, hbig, 4096u, 4096u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(ol == 4096u && result == 4096u);
    CHECK(memcmp(out, big + 4096, 4096u) == 0);
    CHECK(res_read_cmd(f, 0x72u, hbig, 0xFFFFFFFFu, 4u, out, &ol,
                       &result) == WPU_RT_ERR_RES_BOUNDS);
    CHECK(result == (uint32_t)WPU_RES_ERR_RANGE && ol == 0u);
    CHECK(res_read_cmd(f, 0x72u, hbig, 8192u, 4u, out, &ol, &result) ==
          WPU_RT_ERR_RES_BOUNDS);

    /* Oversize staged RES_WRITE (4097 B > FIFO ceiling) fails closed
     * and leaves the active handle untouched. */
    for (i = 0; i < WPU_S1F_MAX_INPUT; i++)
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, 0x00u);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, 0x00u);
    CHECK((rd_status(f) & (WPU_S1F_STATUS_ERR |
                           WPU_S1F_STATUS_CODE_MASK)) ==
          (WPU_S1F_STATUS_ERR | WPU_S1F_ERR_OVERFLOW));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP,
                                 WPU_S1F_OP_RES_WRITE);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, 0x01u);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, 0x10u);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_START);
    CHECK(rd_status(f) == (uint8_t)(WPU_S1F_STATUS_ERR |
                                    WPU_S1F_ERR_TOO_BIG));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CLEAR);
    CHECK((rd_status(f) & (WPU_S1F_STATUS_DONE |
                           WPU_S1F_STATUS_ERR)) == 0u);
    CHECK(res_read_cmd(f, 0x72u, hbig, 0u, 16u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, big, 16u) == 0);
    CHECK(rd_status(f) == WPU_S1F_STATUS_DONE);
}

static void test_res_cancel_and_reap_cleanup(void)
{
    wpu_a2pico2_slot1_fast_t *f = &res_f;
    static uint8_t data[200], expect_b[64];
    uint8_t out[64], out8[8];
    uint16_t ol = 0;
    uint32_t result = 0, h1, h2, h3, hb, words[8];
    uint32_t epoch0;
    uint32_t i;

    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    for (i = 0; i < 200u; i++)
        data[i] = (uint8_t)(i + 1u);
    for (i = 0; i < 64u; i++)
        expect_b[i] = (uint8_t)(0xC0u + i);
    CHECK(res_alloc_cmd(f, 0x51u, 100u, 1u, &h1) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x51u, 200u, 2u, &h2) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x51u, 50u, 3u, &h3) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x52u, 64u, 4u, &hb) == WPU_S1F_ERR_OK);
    CHECK(res_write_cmd(f, 0x51u, h1, 0u, data, 100u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(res_write_cmd(f, 0x51u, h2, 0u, data + 100, 100u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(res_write_cmd(f, 0x52u, hb, 0u, expect_b, 64u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(res_info_cmd(f, 0x51u, words, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(words[6] == 3u && words[7] == 350u);
    CHECK(words[1] == 4u && words[2] == 414u && words[4] == 2u);
    epoch0 = words[0];

    /* RES_CANCEL marks in-flight ops; synchronous wire ops leave none,
     * so the count is 0 and handles/bytes remain intact. */
    CHECK(res_cancel_cmd(f, 0x51u, &result) == WPU_S1F_ERR_OK);
    CHECK(result == 0u);
    CHECK(res_read_cmd(f, 0x51u, h1, 0u, 16u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, data, 16u) == 0);

    /* RES_REAP / RES_CANCEL process-death cleanup. */
    CHECK(res_reap_cmd(f, 0x51u, out8, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(ol == 8u);
    CHECK(rd32_le(out8) == 3u && rd32_le(out8 + 4) == 350u);
    CHECK(result == ((3u << 16) | 350u));
    CHECK(res_info_cmd(f, 0u, words, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(words[0] == epoch0);
    CHECK(words[1] == 1u && words[2] == 64u && words[4] == 1u);
    CHECK(res_info_cmd(f, 0x51u, words, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(words[5] == 0x51u && words[6] == 0u && words[7] == 0u);
    /* Unrelated owner's bytes survive the reap. */
    CHECK(res_read_cmd(f, 0x52u, hb, 0u, 64u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(ol == 64u && memcmp(out, expect_b, 16u) == 0);
    CHECK(res_read_cmd(f, 0x52u, hb, 48u, 16u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(ol == 16u && memcmp(out, expect_b + 48, 16u) == 0);
    CHECK(res_read_cmd(f, 0x51u, h1, 0u, 4u, out, &ol, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(res_write_cmd(f, 0x51u, h2, 0u, data, 4u, &result) ==
          WPU_RT_ERR_RES_STALE);
    CHECK(res_free_cmd(f, 0x51u, h3, &result) == WPU_RT_ERR_RES_STALE);
    /* Reap is idempotent; cancel on a reaped owner -> OWNER. */
    CHECK(res_reap_cmd(f, 0x51u, out8, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(ol == 8u && rd32_le(out8) == 0u && rd32_le(out8 + 4) == 0u);
    CHECK(result == 0u);
    CHECK(res_cancel_cmd(f, 0x51u, &result) == WPU_RT_ERR_RES_OWNER);
    CHECK(result == (uint32_t)WPU_RES_ERR_OWNER);
    /* Reap the last owner: 100% handles/bytes reclaimed and scrubbed. */
    CHECK(res_reap_cmd(f, 0x52u, out8, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(ol == 8u && rd32_le(out8) == 1u && rd32_le(out8 + 4) == 64u);
    CHECK(result == ((1u << 16) | 64u));
    CHECK(res_info_cmd(f, 0u, words, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(words[1] == 0u && words[2] == 0u && words[4] == 0u);
    CHECK(words[3] == WPU_RT_RES_POOL_BYTES && words[0] == epoch0);
    CHECK(res_pool_all_zero(f));
    /* Full-pool capacity recovered after reap. */
    CHECK(res_alloc_cmd(f, 0x53u, WPU_RT_RES_POOL_BYTES, 0u, &h1) ==
          WPU_S1F_ERR_OK);
    CHECK(res_free_cmd(f, 0x53u, h1, &result) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x53u, 8192u, 0u, &h1) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x54u, 8192u, 0u, &h2) == WPU_S1F_ERR_OK);
    CHECK(res_reap_cmd(f, 0x53u, out8, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(res_reap_cmd(f, 0x54u, out8, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(res_pool_all_zero(f));
    CHECK(res_info_cmd(f, 0u, words, &ol, &result) == WPU_S1F_ERR_OK);
    CHECK(words[1] == 0u && words[2] == 0u && words[4] == 0u);
}

static void test_res_cancel_inflight_and_rt_cancel(void)
{
    wpu_a2pico2_slot1_fast_t *f = &res_f;
    static uint8_t img[WPU_RT_MAX_MODULE_BYTES];
    uint8_t out[16], payload[20];
    uint16_t img_len, ol = 0;
    uint32_t result = 0, h;
    uint8_t code;

    wpu_a2pico2_slot1_fast_reset(f);
    rt_reset(f);
    img_len = build_substr(img, sizeof img, "WPU-RT1");
    CHECK(rt_load(f, img, img_len, 0xA270u, 4096u) == WPU_S1F_ERR_OK);
    CHECK(res_alloc_cmd(f, 0x61u, 8u, 0u, &h) == WPU_S1F_ERR_OK);
    CHECK(res_write_cmd(f, 0x61u, h, 0u,
                        (const uint8_t *)"ORIGINAL", 8u, &result) ==
          WPU_S1F_ERR_OK);

    /* Stage RES_WRITE but CTRL.CANCEL before the worker runs it. */
    wr32(payload, 0x61u);
    wr32(payload + 4, h);
    wr32(payload + 8, 0u);
    memcpy(payload + 12, "CHANGED!", 8u);
    rt_stage(f, WPU_S1F_OP_RES_WRITE, payload, 20u);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CANCEL);
    wpu_a2pico2_slot1_fast_poll(f);
    drive_quiet(f);
    CHECK(rd_status(f) == (uint8_t)(WPU_S1F_STATUS_ERR |
                                    WPU_RT_ERR_CANCELLED));
    /* The cancelled write never executed; handle and module survive. */
    CHECK(res_read_cmd(f, 0x61u, h, 0u, 8u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(ol == 8u && memcmp(out, "ORIGINAL", 8u) == 0);
    code = rt_exec_hdr(f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"WPU-RT1", 7u, &result, out,
                       &ol);
    CHECK(code == WPU_S1F_ERR_OK && result == 1u);

    /* RT_CANCEL preserves resource handles and published modules. */
    CHECK(res_write_cmd(f, 0x61u, h, 0u,
                        (const uint8_t *)"CHANGED!", 8u, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(rt_cmd(f, WPU_S1F_OP_RT_CANCEL, NULL, 0u, &result, NULL,
                 NULL) == WPU_S1F_ERR_OK);
    CHECK(res_read_cmd(f, 0x61u, h, 0u, 8u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(ol == 8u && memcmp(out, "CHANGED!", 8u) == 0);
    code = rt_exec_hdr(f, WPU_S1F_OP_RT_EXEC, 0xA270u, 4, 0,
                       (const uint8_t *)"WPU-RT1", 7u, &result, out,
                       &ol);
    CHECK(code == WPU_S1F_ERR_OK && result == 1u);

    /* Idle CTRL.CLEAR request stays scoped to session cleanup too. */
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CLEAR);
    CHECK(res_read_cmd(f, 0x61u, h, 0u, 8u, out, &ol, &result) ==
          WPU_S1F_ERR_OK);
    CHECK(memcmp(out, "CHANGED!", 8u) == 0);
}

/* Linked into the test_wpu_a2pico2_slot1_fast binary (SLOT1_FAST_SRC);
 * returns its failure count. */
int wpu_rt_fast_test_run(void)
{
    test_info_and_caps();
    test_load_exec_oneshot();
    test_streaming_invariance();
    test_malformed();
    test_fuel_exhaustion();
    test_cancel_unload_reset();
    test_slot_exhaustion_and_legacy();
    test_abort_races_and_stale_output();
    test_sd_cache_caps_and_hit();
    test_sd_cache_errors_preserve_state();
    test_sd_cache_write_through();
    test_res_caps_and_roundtrip();
    test_res_stale_and_reset();
    test_res_owner_isolation();
    test_res_quotas_and_bounds();
    test_res_malformed_and_outlen_cap();
    test_res_cancel_and_reap_cleanup();
    test_res_cancel_inflight_and_rt_cancel();
    printf("test_wpu_rt_fast: %d checks, %d failures\n", checks, failures);
    return failures;
}

/* A2-4098 differential oracle + adversarial suite for the dynamically
 * loaded wpu_mod_v1 geometry module (0xA2C3). Drives the real host
 * runtime model (wpu_rt_host_load + wpu_rt_host_exec_oneshot) and checks
 * bit-for-bit identity vs the wpu_geom_ref.h CPU reference and the
 * native ABI implementation. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wpu_geom_mod.h"
#include "wpu_geom_native.h"
#include "wpu_geom_ref.h"
#include "wpu_rt_host.h"

static int g_fail;
static unsigned long g_checks, g_frames;
#define CHECK(c, ...)                                                          \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(c)) {                                                            \
            g_fail++;                                                          \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);               \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
            if (g_fail > 20) exit(1);                                          \
        }                                                                      \
    } while (0)

static uint8_t g_img[WPU_GEOM_MOD_MAX];
static uint32_t g_img_len;
static uint8_t g_arena[WPU_GEOM_MEM_CEILING];
static wpu_rt_host_t g_rt;
static uint32_t g_max_steps[WPU_GEOM_MESH_COUNT];

static const uint16_t VPW[4] = {80, 40, 280, 560};
static const uint8_t VPH[4] = {24, 48, 192, 192};

static size_t mkreq(uint8_t *r, uint8_t mesh, uint8_t ax, uint8_t ay,
                    uint8_t az, uint16_t w, uint8_t h, uint8_t asx,
                    uint8_t asy, uint8_t nin)
{
    r[0] = mesh; r[1] = ax; r[2] = ay; r[3] = az;
    r[4] = (uint8_t)w; r[5] = (uint8_t)(w >> 8); r[6] = h;
    r[7] = asx; r[8] = asy; r[9] = nin; r[10] = 1; r[11] = 0;
    return 12;
}

/* Run one request through VM + native + ref; require identical bytes. */
static void diff1(const uint8_t *req, size_t len, int expect_ok)
{
    uint8_t ref[256], nat[256], vm[256];
    size_t rl, nl;
    uint32_t i;
    int rc;
    memset(ref, 0xA5, sizeof ref);
    rl = wpu_geom_ref_exec(req, len, ref);
    nl = wpu_geom_native_exec(req, len, nat, sizeof nat);
    rc = wpu_rt_host_exec_oneshot(&g_rt, WPU_GEOM_MODULE_ID, req, len, 256);
    CHECK(rc == WPU_S1F_ERR_OK, "exec rc=%d", rc);
    CHECK(g_rt.out_len == rl && nl == rl && g_rt.result == rl,
          "len ref=%zu nat=%zu vm=%u res=%u", rl, nl, g_rt.out_len,
          g_rt.result);
    CHECK(expect_ok ? rl > 0 : rl == 0, "expect_ok=%d rl=%zu", expect_ok, rl);
    for (i = 0; i < g_rt.out_len && i < 256; i++)
        vm[i] = wpu_rt_host_fifo_read(&g_rt);
    CHECK(memcmp(vm, ref, rl) == 0 && memcmp(nat, ref, rl) == 0,
          "bytes differ mesh=%u a=%u,%u,%u", req[0], req[1], req[2], req[3]);
    if (rl > 0 && req[0] < WPU_GEOM_MESH_COUNT &&
        g_rt.last_vm_steps > g_max_steps[req[0]])
        g_max_steps[req[0]] = g_rt.last_vm_steps;
    g_frames++;
}

static void load_default(void)
{
    g_img_len = wpu_geom_build(g_img, sizeof g_img, 0);
    CHECK(g_img_len > 0, "build");
    CHECK(wpu_verify(g_img, g_img_len) == WPU_OK, "verify");
    wpu_rt_host_init(&g_rt, g_arena, sizeof g_arena);
    CHECK(wpu_rt_host_load(&g_rt, g_img, g_img_len) == WPU_S1F_ERR_OK, "load");
}

static void test_opcodes_frozen(void)
{
    /* Walk the code: every opcode must be in the frozen 0x00..0x1A set. */
    uint32_t off = WPU_HEADER_LEN + WPU_GEOM_IMPORT_COUNT * WPU_IMPORT_LEN;
    uint32_t pc = 0, code_len = g_img_len - off;
    while (pc < code_len) {
        uint8_t op = g_img[off + pc];
        CHECK(op <= WPU_OP_MOD, "non-frozen opcode 0x%02x at %u", op, pc);
        pc += (op == WPU_OP_PUSH || op == WPU_OP_JMP || op == WPU_OP_JZ ||
               op == WPU_OP_JNZ || op == WPU_OP_CALL_HOST) ? 5u : 1u;
    }
    CHECK(pc == code_len, "code tiling");
}

static void test_sweeps(void)
{
    static const uint8_t edge[5] = {0, 64, 128, 192, 255};
    uint8_t req[12];
    unsigned m, v, a, b, c;
    for (m = 0; m < WPU_GEOM_MESH_COUNT; m++) {
        for (v = 0; v < 4; v++) {
            /* full 256-angle sweep on each axis independently and jointly */
            for (a = 0; a < 256; a++) {
                diff1(req, mkreq(req, (uint8_t)m, (uint8_t)a, 0, 0, VPW[v], VPH[v], 1, 1, 0), 1);
                diff1(req, mkreq(req, (uint8_t)m, 0, (uint8_t)a, 0, VPW[v], VPH[v], 1, 1, 0), 1);
                diff1(req, mkreq(req, (uint8_t)m, 0, 0, (uint8_t)a, VPW[v], VPH[v], 1, 1, 0), 1);
                diff1(req, mkreq(req, (uint8_t)m, (uint8_t)a, (uint8_t)(a * 2u), (uint8_t)(a / 2u + 1u), VPW[v], VPH[v], 1, 1, 0), 1);
            }
            for (a = 0; a < 5; a++)
                for (b = 0; b < 5; b++)
                    for (c = 0; c < 5; c++)
                        diff1(req, mkreq(req, (uint8_t)m, edge[a], edge[b], edge[c], VPW[v], VPH[v], (uint8_t)(v == 2 ? 2 : 0), (uint8_t)(v == 1 ? 2 : 0), 0), 1);
        }
    }
}

static void test_inline(void)
{
    uint8_t req[12 + 3 * 64];
    unsigned trial, i, v;
    uint32_t s = 0x4098u;
    int clamped = 0, neg = 0;
    for (trial = 0; trial < 3000; trial++) {
        unsigned n = 1u + trial % 64u;
        v = trial % 4u;
        mkreq(req, WPU_GEOM_MESH_INLINE, (uint8_t)(trial * 7u), (uint8_t)(trial * 13u),
              (uint8_t)(trial * 29u), VPW[v], VPH[v], (uint8_t)(trial % 17u),
              (uint8_t)((trial / 17u) % 17u), (uint8_t)n);
        for (i = 0; i < 3u * n; i++) {
            s = s * 1103515245u + 12345u;
            req[12 + i] = (uint8_t)(s >> 16);
            if ((int8_t)req[12 + i] < 0) neg = 1;
        }
        diff1(req, 12 + 3 * n, 1);
        for (i = 0; i < n; i++)
            if (g_rt.out_buf[i * 4 + 3] & 16u) clamped = 1;
    }
    /* explicit depth < 40 clamp: far-negative z vertex at zero rotation */
    /* (-127, 0, -127) rotated ay=224 (-45 deg): rz = -179 -> depth 1 -> 40 */
    mkreq(req, WPU_GEOM_MESH_INLINE, 0, 224, 0, 280, 192, 1, 1, 1);
    req[12] = (uint8_t)-127; req[13] = 0; req[14] = (uint8_t)-127;
    diff1(req, 15, 1);
    CHECK(g_rt.out_buf[3] & 16u, "depth clamp flag");
    CHECK(neg, "negative coords exercised");
    CHECK(clamped, "depth<40 clamp exercised in random inline set");
}

static void expect_reject(const uint8_t *req, size_t len, const char *what)
{
    int rc = wpu_rt_host_exec_oneshot(&g_rt, WPU_GEOM_MODULE_ID, req, len, 256);
    CHECK(rc == WPU_S1F_ERR_OK && g_rt.result == 0 && g_rt.out_len == 0,
          "reject %s rc=%d res=%u", what, rc, g_rt.result);
    CHECK(wpu_geom_ref_exec(req, len, (uint8_t[256]){0}) == 0, "ref reject %s", what);
}

static void test_adversarial(void)
{
    uint8_t req[12 + 3 * 65 + 4], bad[WPU_GEOM_MOD_MAX], small[WPU_GEOM_MOD_MAX];
    uint32_t sl;
    int rc;
    mkreq(req, 0, 1, 2, 3, 80, 24, 1, 1, 0);
    expect_reject(req, 11, "short request");
    expect_reject(req, 0, "empty request");
    expect_reject(req, 13, "long request (mesh mode)");
    mkreq(req, 4, 1, 2, 3, 80, 24, 1, 1, 0); expect_reject(req, 12, "bad mesh id");
    mkreq(req, 0, 1, 2, 3, 80, 24, 1, 1, 1); expect_reject(req, 12, "nin in mesh mode");
    mkreq(req, 0, 1, 2, 3, 0, 24, 1, 1, 0); expect_reject(req, 12, "vp_w 0");
    mkreq(req, 0, 1, 2, 3, 561, 24, 1, 1, 0); expect_reject(req, 12, "vp_w > 560");
    mkreq(req, 0, 1, 2, 3, 80, 0, 1, 1, 0); expect_reject(req, 12, "vp_h 0");
    mkreq(req, 0, 1, 2, 3, 80, 193, 1, 1, 0); expect_reject(req, 12, "vp_h > 192");
    mkreq(req, 0, 1, 2, 3, 80, 24, 17, 1, 0); expect_reject(req, 12, "aspect_x > 16");
    mkreq(req, 0, 1, 2, 3, 80, 24, 1, 17, 0); expect_reject(req, 12, "aspect_y > 16");
    mkreq(req, 0, 1, 2, 3, 80, 24, 1, 1, 0); req[10] = 2; expect_reject(req, 12, "version");
    mkreq(req, 0, 1, 2, 3, 80, 24, 1, 1, 0); req[11] = 1; expect_reject(req, 12, "reserved");
    mkreq(req, 0xFF, 1, 2, 3, 80, 24, 1, 1, 0); expect_reject(req, 12, "inline N == 0");
    memset(req + 12, 0, sizeof req - 12);
    mkreq(req, 0xFF, 1, 2, 3, 80, 24, 1, 1, 65); expect_reject(req, 12 + 195, "inline N > 64");
    mkreq(req, 0xFF, 1, 2, 3, 80, 24, 1, 1, 4); expect_reject(req, 12 + 11, "inline length short");
    expect_reject(req, 12 + 13, "inline length long");
    /* runtime still healthy after rejects */
    mkreq(req, 3, 9, 8, 7, 560, 192, 1, 1, 0); diff1(req, 12, 1);
    /* max_out smaller than N*4 -> runtime overflow fail-closed */
    rc = wpu_rt_host_exec_oneshot(&g_rt, WPU_GEOM_MODULE_ID, req, 12, 255);
    CHECK(rc == WPU_S1F_ERR_OVERFLOW && g_rt.out_len == 0, "overflow rc=%d", rc);
    /* oversize request > ONESHOT limit */
    rc = wpu_rt_host_exec_oneshot(&g_rt, WPU_GEOM_MODULE_ID, req, 5000, 256);
    CHECK(rc == WPU_S1F_ERR_TOO_BIG, "too big rc=%d", rc);

    /* corrupted module CRC / code byte -> load + verify reject */
    memcpy(bad, g_img, g_img_len);
    bad[36] ^= 1u;
    CHECK(wpu_verify(bad, g_img_len) != WPU_OK, "crc corrupt verify");
    {
        wpu_rt_host_t r2; static uint8_t a2[WPU_GEOM_MEM_CEILING];
        wpu_rt_host_init(&r2, a2, sizeof a2);
        rc = wpu_rt_host_load(&r2, bad, g_img_len);
        CHECK(rc != WPU_S1F_ERR_OK, "crc corrupt load rc=%d", rc);
        memcpy(bad, g_img, g_img_len);
        bad[g_img_len - 3] ^= 0x40u;
        rc = wpu_rt_host_load(&r2, bad, g_img_len);
        CHECK(rc != WPU_S1F_ERR_OK, "code corrupt load rc=%d", rc);
        rc = wpu_rt_host_exec_oneshot(&r2, WPU_GEOM_MODULE_ID, req, 12, 256);
        CHECK(rc == WPU_RT_ERR_NO_MODULE, "exec after failed load rc=%d", rc);
    }
    /* fuel exhaustion fail-closed: same code, 1000-instruction budget */
    sl = wpu_geom_build(small, sizeof small, 1000u);
    CHECK(sl == g_img_len, "small-fuel build");
    {
        wpu_rt_host_t r3; static uint8_t a3[WPU_GEOM_MEM_CEILING];
        wpu_rt_host_init(&r3, a3, sizeof a3);
        CHECK(wpu_rt_host_load(&r3, small, sl) == WPU_S1F_ERR_OK, "load small");
        rc = wpu_rt_host_exec_oneshot(&r3, WPU_GEOM_MODULE_ID, req, 12, 256);
        CHECK(rc == WPU_RT_ERR_FUEL && r3.out_len == 0 && r3.result == 0 &&
              wpu_rt_host_fifo_read(&r3) == 0, "fuel fail-closed rc=%d", rc);
    }
    /* mid-exec cancel + recovery (streaming session cancelled) */
    rc = wpu_rt_host_exec_begin(&g_rt, WPU_GEOM_MODULE_ID, 256);
    CHECK(rc == WPU_S1F_ERR_OK, "begin rc=%d", rc);
    rc = wpu_rt_host_exec_oneshot(&g_rt, WPU_GEOM_MODULE_ID, req, 12, 256);
    CHECK(rc == WPU_RT_ERR_BAD_STATE, "oneshot during session rc=%d", rc);
    rc = wpu_rt_host_cancel(&g_rt);
    CHECK(rc == WPU_RT_ERR_CANCELLED && !g_rt.session_active, "cancel rc=%d", rc);
    CHECK(g_rt.out_len == 0 && wpu_rt_host_fifo_read(&g_rt) == 0, "cancel clears output");
    mkreq(req, 2, 200, 100, 50, 40, 48, 0, 0, 0); diff1(req, 12, 1);
}

int main(void)
{
    unsigned m;
    load_default();
    test_opcodes_frozen();
    test_sweeps();
    test_inline();
    test_adversarial();
    printf("wpu_geom: module_bytes=%u code_bytes=%u", g_img_len,
           g_img_len - (WPU_HEADER_LEN + WPU_GEOM_IMPORT_COUNT * WPU_IMPORT_LEN));
    for (m = 0; m < WPU_GEOM_MESH_COUNT; m++)
        printf(" %s_max_fuel=%u", wpu_geom_meshes[m].name, g_max_steps[m]);
    printf(" frames=%lu checks=%lu failures=%d\n", g_frames, g_checks, g_fail);
    if (g_fail) { printf("wpu_geom: FAIL\n"); return 1; }
    printf("wpu_geom: PASS\n");
    return 0;
}

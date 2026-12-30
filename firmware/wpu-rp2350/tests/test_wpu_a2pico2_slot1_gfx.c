/* test_wpu_a2pico2_slot1_gfx.c - A2-4294 host qualification for the
 * A2Pico2 Slot-1 GFX ABI/register/FIFO bridge + portable wpu-gfx core.
 *
 * HOST only, deterministic plain + ASan/UBSan. Drives the real Slot-1
 * fast-plane command/FIFO state machine (Core-1 stage/START/BUSY/poll,
 * Core-0 worker handoff/reconcile) and reconstructs HGR Page 1 / Page 2
 * bit-exact from the RX-FIFO span stream against an independent core
 * ctx. Also covers capability discovery, handle lifecycle/stale errors,
 * malformed-argument negative controls, busy/START-ignore, all span
 * modes, owner cleanup, CTRL.RESET / GPIO_RESET abort recovery, and the
 * board-agnostic wpu_gfx_hal_t binding. Zero hardware, zero kernel bytes. */
#include "wpu_a2pico2_slot1_fast.h"
#include "wpu_a2pico2_slot1_gfx.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static wpu_a2pico2_slot1_fast_t g_fast;
static uint8_t g_out[WPU_GFX_SLOT1_OUT_MAX + 64u];
static uint8_t g_pages[WPU_GFX_HGR_PAGES][WPU_GFX_HGR_BYTES];
static uint8_t g_expect[WPU_GFX_HGR_BYTES];
static wpu_gfx_ctx_t g_mirror;

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void reset_plane(void)
{
    wpu_gfx_slot1_init();
    wpu_a2pico2_slot1_fast_reset(&g_fast);
}

static uint32_t test_hgr_row_off(uint32_t y)
{
    return (y & 7u) * 1024u + ((y >> 3) & 1u) * 128u +
           ((y >> 4) & 3u) * 256u +
           (y >> 6) * WPU_GFX_HGR_ROW_BYTES;
}

static int test_page_visible_matches(const uint8_t *page,
                                     const uint8_t *expect)
{
    uint32_t y;
    for (y = 0u; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t off = test_hgr_row_off(y);
        if (memcmp(page + off, expect + off, WPU_GFX_HGR_ROW_BYTES) != 0)
            return 0;
    }
    return 1;
}

static int test_page_holes_match(const uint8_t *page, uint8_t seed)
{
    uint32_t y;
    size_t x, i = 0;
    uint8_t mask[WPU_GFX_HGR_BYTES];
    memset(mask, 0, sizeof mask);
    for (y = 0u; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t off = test_hgr_row_off(y);
        memset(mask + off, 1, WPU_GFX_HGR_ROW_BYTES);
    }
    for (x = 0; x < WPU_GFX_HGR_BYTES; x++)
        if (!mask[x] && page[x] != seed) i++;
    return i == 0u;
}

static uint16_t pb_builtin(uint8_t *p, uint32_t owner, uint8_t mesh_id)
{
    memset(p, 0, 8);
    wr32(p, owner);
    p[4] = mesh_id;
    return 8;
}

static uint16_t pb_begin(uint8_t *p, uint8_t bg, uint8_t frame)
{
    p[0] = bg;
    p[1] = frame;
    return 2;
}

static uint16_t pb_wire(uint8_t *p, uint32_t owner, uint32_t handle,
                        uint8_t ax, uint8_t ay, uint8_t az, uint8_t color)
{
    wr32(p, owner);
    wr32(p + 4, handle);
    p[8] = ax;
    p[9] = ay;
    p[10] = az;
    p[11] = color;
    return 12;
}

static uint16_t pb_solid(uint8_t *p, uint32_t owner, uint32_t handle,
                         uint8_t ax, uint8_t ay, uint8_t az, uint8_t color,
                         uint8_t mode)
{
    wr32(p, owner);
    wr32(p + 4, handle);
    p[8] = ax;
    p[9] = ay;
    p[10] = az;
    p[11] = color;
    p[12] = mode;
    p[13] = 0;
    return 14;
}

static uint16_t pb_flush(uint8_t *p, uint8_t page, uint8_t gap, uint8_t whole)
{
    p[0] = page;
    p[1] = gap;
    p[2] = whole;
    p[3] = 0;
    return 4;
}

static uint8_t plane_cmd_ex(uint8_t op, const uint8_t *payload,
                            uint16_t len, uint8_t *out, uint16_t out_cap,
                            uint16_t *out_len, uint32_t *result,
                            int clear_first)
{
    uint16_t i;
    uint16_t n = 0;
    uint32_t res = 0;
    uint8_t st;
    unsigned guard = 0;

    if (clear_first)
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                     WPU_S1F_CTRL_CLEAR);
    for (i = 0; i < len; i++)
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENHI,
                                 (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_START);
    st = wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS);
    while ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) == 0u &&
           (st & WPU_S1F_STATUS_BUSY) != 0u) {
        if (guard++ >= 100000u) {
            CHECK(0 && "gfx command poll bound exceeded");
            break;
        }
        (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
        wpu_a2pico2_slot1_fast_poll(&g_fast);
        st = wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS);
    }
    res = (uint32_t)wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_RES0) |
          ((uint32_t)wpu_a2pico2_slot1_fast_read(&g_fast, 0xBu) << 8) |
          ((uint32_t)wpu_a2pico2_slot1_fast_read(&g_fast, 0xCu) << 16) |
          ((uint32_t)wpu_a2pico2_slot1_fast_read(&g_fast, 0xDu) << 24);
    n = (uint16_t)(wpu_a2pico2_slot1_fast_read(&g_fast, 0xEu) |
                   ((uint16_t)wpu_a2pico2_slot1_fast_read(&g_fast, 0xFu) << 8));
    if ((st & WPU_S1F_STATUS_DONE) != 0u && (st & WPU_S1F_STATUS_ERR) == 0u) {
        CHECK(n <= out_cap);
        for (i = 0; i < n; i++) {
            uint8_t b = wpu_a2pico2_slot1_fast_read(&g_fast,
                                                    WPU_S1F_REG_FIFO);
            if (out != NULL && i < out_cap)
                out[i] = b;
        }
        CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    } else {
        CHECK(n == 0u);
    }
    if (out_len != NULL)
        *out_len = n;
    if (result != NULL)
        *result = res;
    return st;
}

static uint8_t plane_cmd(uint8_t op, const uint8_t *payload, uint16_t len,
                         uint8_t *out, uint16_t out_cap, uint16_t *out_len,
                         uint32_t *result)
{
    return plane_cmd_ex(op, payload, len, out, out_cap, out_len, result, 1);
}

static uint8_t expect_done(uint8_t op, const uint8_t *payload, uint16_t len,
                           uint8_t *out, uint16_t out_cap, uint16_t *out_len,
                           uint32_t *result)
{
    uint8_t st = plane_cmd(op, payload, len, out, out_cap, out_len, result);
    CHECK(st == WPU_S1F_STATUS_DONE);
    return st;
}

/* GFX_COMMIT must be started WITHOUT CTRL.CLEAR: CLEAR while a flush is
 * pending/undrained is specified to invalidate that pending batch. */
static void cmd_commit(uint8_t page, uint32_t seq)
{
    uint8_t p[5];
    uint16_t n = 0;
    uint32_t res = 0;

    p[0] = page;
    wr32(p + 1, seq);
    CHECK(plane_cmd_ex(WPU_S1F_OP_GFX_COMMIT, p, 5u, g_out, sizeof g_out,
                       &n, &res, 0) == WPU_S1F_STATUS_DONE);
    CHECK(n == 0u && res == 0u);
}

static void apply_and_commit(uint8_t page, uint16_t flen)
{
    CHECK(wpu_gfx_apply_hgr_scanlines(g_pages[page], g_out, flen) == 0);
    cmd_commit(page, wpu_gfx_arena.seq);
}

static void expect_sync_err(uint8_t op, const uint8_t *payload, uint16_t len,
                            uint8_t code)
{
    uint16_t n = 0;
    uint32_t res = 0;
    uint8_t st = plane_cmd(op, payload, len, g_out, sizeof g_out, &n, &res);

    CHECK(st == (uint8_t)(WPU_S1F_STATUS_ERR | code));
    CHECK(n == 0u && res == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
}

static void expect_async_err(uint8_t op, const uint8_t *payload, uint16_t len,
                             uint8_t code, uint32_t raw_result)
{
    uint16_t n = 0;
    uint32_t res = 0;
    uint8_t st = plane_cmd(op, payload, len, g_out, sizeof g_out, &n, &res);

    CHECK(st == (uint8_t)(WPU_S1F_STATUS_ERR | code));
    CHECK(n == 0u);
    CHECK(res == raw_result);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
}

static uint32_t cmd_builtin(uint32_t owner, uint8_t id)
{
    uint8_t p[8];
    uint16_t n = 0;
    uint32_t res = 0;
    uint16_t len = pb_builtin(p, owner, id);

    expect_done(WPU_S1F_OP_GFX_MESH_BUILTIN, p, len, g_out, sizeof g_out,
                &n, &res);
    CHECK(n == 0u && res != 0u && (res >> 28) == WPU_GFX_KIND_MESH);
    CHECK(WPU_GFX_HANDLE_SLOT(res) < WPU_GFX_MAX_SLOTS);
    CHECK(WPU_GFX_HANDLE_GEN(res) != 0u);
    return res;
}

static void cmd_begin(uint8_t bg, uint8_t frame)
{
    uint8_t p[2];
    uint16_t n = 0;
    uint32_t res = 0;
    expect_done(WPU_S1F_OP_GFX_BEGIN_FRAME, p, pb_begin(p, bg, frame),
                g_out, sizeof g_out, &n, &res);
    CHECK(n == 0u && res == 0u);
}

static void cmd_draw_wire(uint32_t owner, uint32_t handle, uint8_t ax,
                          uint8_t ay, uint8_t az, uint8_t color)
{
    uint8_t p[12];
    uint16_t n = 0;
    uint32_t res = 0;
    expect_done(WPU_S1F_OP_GFX_DRAW_WIRE, p,
                pb_wire(p, owner, handle, ax, ay, az, color),
                g_out, sizeof g_out, &n, &res);
    CHECK(n == 0u && res == 0u);
}

static void cmd_draw_solid(uint32_t owner, uint32_t handle, uint8_t ax,
                           uint8_t ay, uint8_t az, uint8_t color,
                           uint8_t mode)
{
    uint8_t p[14];
    uint16_t n = 0;
    uint32_t res = 0;
    expect_done(WPU_S1F_OP_GFX_DRAW_SOLID, p,
                pb_solid(p, owner, handle, ax, ay, az, color, mode),
                g_out, sizeof g_out, &n, &res);
    CHECK(n == 0u && res == 0u);
}

static uint16_t cmd_flush(uint8_t page, uint8_t gap, uint8_t whole,
                          uint32_t *result)
{
    uint8_t p[4];
    uint16_t n = 0;
    uint32_t res = 0;
    expect_done(WPU_S1F_OP_GFX_FLUSH_HGR, p, pb_flush(p, page, gap, whole),
                g_out, sizeof g_out, &n, &res);
    CHECK(res == n);
    if (result != NULL)
        *result = res;
    return n;
}

static void cmd_invalidate(uint8_t scope)
{
    uint8_t p[1];
    uint16_t n = 0;
    uint32_t res = 0;
    p[0] = scope;
    expect_done(WPU_S1F_OP_GFX_INVALIDATE, p, 1u, g_out, sizeof g_out,
                &n, &res);
    CHECK(n == 0u && res == 0u);
}

/* Validate the canonical A2-4305 scanline span wire (logical rows
 * y=0..191, 40 visible bytes/row, terminal 4-byte EOF sentinel) and
 * return total payload bytes covered, or -1 on malformed/out-of-range
 * record. */
static int validate_span_wire(const uint8_t *sp, size_t len)
{
    size_t off = 0, bytes = 0;
    int eof = 0;

    while (off < len) {
        uint16_t row;
        uint8_t boff, clen;

        if (len - off < WPU_GFX_SPAN_HDR)
            return -1;
        row = (uint16_t)(sp[off] | ((uint16_t)sp[off + 1] << 8));
        boff = sp[off + 2];
        clen = sp[off + 3];
        if (row == WPU_GFX_SPAN_EOF_ROW) {
            if (boff != 0u || clen != 0u ||
                off + WPU_GFX_SPAN_HDR != len)
                return -1;
            eof = 1;
            off += WPU_GFX_SPAN_HDR;
            break;
        }
        if (row >= WPU_GFX_HGR_SCANLINES || clen == 0u ||
            (uint32_t)boff + (uint32_t)clen > WPU_GFX_HGR_ROW_BYTES ||
            off + WPU_GFX_SPAN_HDR + clen > len)
            return -1;
        off += WPU_GFX_SPAN_HDR + clen;
        bytes += clen;
    }
    if (!eof || off != len || bytes == 0u ||
        bytes > (size_t)WPU_GFX_HGR_SCANLINES * WPU_GFX_HGR_ROW_BYTES)
        return -1;
    return (int)bytes;
}

static void test_info_and_caps(void)
{
    uint16_t n = 0;
    uint32_t res = 0;

    reset_plane();
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_ID0) == 'W');
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_ID1) == 'P');
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_SLOT) == 1u);
    expect_done(WPU_S1F_OP_GFX_INFO, NULL, 0u, g_out, sizeof g_out, &n, &res);
    CHECK(res == WPU_GFX_ABI_V1 && n == WPU_GFX_INFO_BYTES);
    CHECK((int)validate_span_wire(g_out, n) < 0); /* not a span stream */
    CHECK(rd32(g_out + WPU_GFX_INFO_OFF_SIGNATURE) ==
          WPU_GFX_INFO_SIGNATURE);
    CHECK(rd32(g_out + WPU_GFX_INFO_OFF_ABI) == WPU_GFX_ABI_V1);
    CHECK((uint16_t)(g_out[8] | ((uint16_t)g_out[9] << 8)) == WPU_GFX_W);
    CHECK((uint16_t)(g_out[10] | ((uint16_t)g_out[11] << 8)) == WPU_GFX_H);
    CHECK((uint16_t)(g_out[12] | ((uint16_t)g_out[13] << 8)) ==
          WPU_GFX_HGR_BYTES);
    CHECK(g_out[WPU_GFX_INFO_OFF_HGR_PAGES] == WPU_GFX_HGR_PAGES);
    CHECK(g_out[WPU_GFX_INFO_OFF_SPAN_GAP] == WPU_GFX_SPAN_MERGE_GAP);
    CHECK(g_out[WPU_GFX_INFO_OFF_WHOLE_ROW] == 0u);
    CHECK((g_out[WPU_GFX_INFO_OFF_FLAGS] &
           (WPU_GFX_INFO_FLAG_HGR | WPU_GFX_INFO_FLAG_DUAL_N2 |
            WPU_GFX_INFO_FLAG_ZBUF16 | WPU_GFX_INFO_FLAG_GAP4_DEFAULT |
            WPU_GFX_INFO_FLAG_MAZE | WPU_GFX_INFO_FLAG_CUSTOM_MESH |
            WPU_GFX_INFO_FLAG_PG_STREAM)) ==
          (WPU_GFX_INFO_FLAG_HGR | WPU_GFX_INFO_FLAG_DUAL_N2 |
           WPU_GFX_INFO_FLAG_ZBUF16 | WPU_GFX_INFO_FLAG_GAP4_DEFAULT |
           WPU_GFX_INFO_FLAG_MAZE | WPU_GFX_INFO_FLAG_CUSTOM_MESH |
           WPU_GFX_INFO_FLAG_PG_STREAM));
    CHECK((uint16_t)(g_out[18] | ((uint16_t)g_out[19] << 8)) ==
          WPU_GFX_MAX_SLOTS);
    CHECK((uint16_t)(g_out[20] | ((uint16_t)g_out[21] << 8)) ==
          WPU_GFX_MAX_MESH_VERTS);
    CHECK((uint16_t)(g_out[22] | ((uint16_t)g_out[23] << 8)) ==
          WPU_GFX_MAX_MESH_TRIS);
    CHECK((uint16_t)(g_out[24] | ((uint16_t)g_out[25] << 8)) ==
          WPU_GFX_MAX_TEXELS);
    CHECK((uint16_t)(g_out[26] | ((uint16_t)g_out[27] << 8)) == 16u);
    CHECK(rd32(g_out + WPU_GFX_INFO_OFF_MAX_SPAN) == WPU_GFX_SLOT1_OUT_MAX);
    CHECK(wpu_gfx_ctx_bytes() <= 220000u);
    CHECK(wpu_gfx_ctx_bytes() == sizeof(wpu_gfx_ctx_t));
}

static void test_mesh_lifecycle_and_errors(void)
{
    uint8_t p[64], q[16];
    uint16_t n = 0;
    uint32_t res = 0, h[WPU_GFX_MAX_SLOTS + 1u];
    uint32_t old_handle, new_handle;
    unsigned i;

    reset_plane();
    memset(q, 0, sizeof q);
    /* Builtin minimal payload fixes: constructed handle + generation. */
    expect_sync_err(WPU_S1F_OP_GFX_MESH_BUILTIN, q, 7u,
                    WPU_S1F_GFX_ERR_LENGTH);
    memset(q, 0, sizeof q);
    wr32(q, 0u); q[4] = 0u;
    expect_sync_err(WPU_S1F_OP_GFX_MESH_BUILTIN, q, 8u,
                    WPU_S1F_GFX_ERR_PARAM);
    wr32(q, 7u); q[4] = 5u;
    expect_sync_err(WPU_S1F_OP_GFX_MESH_BUILTIN, q, 8u,
                    WPU_S1F_GFX_ERR_PARAM);
    wr32(q, 7u); q[4] = 0u; q[5] = 1u;
    expect_sync_err(WPU_S1F_OP_GFX_MESH_BUILTIN, q, 8u,
                    WPU_S1F_GFX_ERR_PARAM);

    /* Fill all slots; 17th reports FULL with raw core status in RESULT. */
    for (i = 0; i < WPU_GFX_MAX_SLOTS; i++) {
        h[i] = cmd_builtin(41u, (uint8_t)(i & 1u ? 2u : 0u));
    }
    for (i = 0; i < WPU_GFX_MAX_SLOTS; i++) {
        unsigned j;
        for (j = 0; j < i; j++)
            CHECK(h[i] != h[j]);
    }
    /* Builtin create is async; FULL publishes raw core status. */
    {
        uint16_t len = pb_builtin(q, 41u, 0u);
        uint8_t st = plane_cmd(WPU_S1F_OP_GFX_MESH_BUILTIN, q, len,
                               g_out, sizeof g_out, &n, &res);
        CHECK(st == (uint8_t)(WPU_S1F_STATUS_ERR | WPU_S1F_GFX_ERR_FULL));
        CHECK(res == WPU_GFX_ERR_FULL && n == 0u);
    }

    /* Destroy wrong owner / stale / valid. */
    wr32(q, 99u); wr32(q + 4, h[0]);
    expect_async_err(WPU_S1F_OP_GFX_DESTROY, q, 8u,
                     WPU_S1F_GFX_ERR_OWNER, WPU_GFX_ERR_OWNER);
    wr32(q, 41u); wr32(q + 4, h[0]);
    expect_done(WPU_S1F_OP_GFX_DESTROY, q, 8u, g_out, sizeof g_out,
                &n, &res);
    CHECK(n == 0u && res == 0u);
    old_handle = h[0];
    expect_async_err(WPU_S1F_OP_GFX_DESTROY, q, 8u,
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
    /* Recreate gets a fresh generation handle; old handle stays stale. */
    new_handle = cmd_builtin(41u, 0u);
    CHECK(new_handle != old_handle);
    wr32(q, 41u); wr32(q + 4, old_handle);
    expect_async_err(WPU_S1F_OP_GFX_DESTROY, q, 8u,
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
    /* Owner mismatch on draw. */
    {
        uint8_t w[12];
        uint16_t wl = pb_wire(w, 42u, new_handle, 1, 2, 3, 4);
        expect_async_err(WPU_S1F_OP_GFX_DRAW_WIRE, w, wl,
                         WPU_S1F_GFX_ERR_OWNER, WPU_GFX_ERR_OWNER);
    }

    /* Custom mesh create/draw/destroy/recreate. */
    reset_plane();
    memset(p, 0, sizeof p);
    wr32(p, 43u);
    p[4] = 3u; p[5] = 0u; p[6] = 1u; p[7] = 0u;
    /* verts at 8..16: (0,0,0),(24,0,0),(0,24,0) */
    p[8 + 0] = 0; p[8 + 1] = 0; p[8 + 2] = 0;
    p[8 + 3] = 24; p[8 + 4] = 0; p[8 + 5] = 0;
    p[8 + 6] = 0; p[8 + 7] = 24; p[8 + 8] = 0;
    p[17] = 0; p[18] = 1; p[19] = 2;
    expect_done(WPU_S1F_OP_GFX_MESH_CREATE, p, 20u, g_out, sizeof g_out,
                &n, &res);
    CHECK(n == 0u && res != 0u);
    {
        uint32_t custom = res;
        uint8_t w[12], d[8];
        uint16_t wl;

        cmd_draw_wire(43u, custom, 5, 7, 9, 15);
        wr32(d, 43u); wr32(d + 4, custom);
        expect_done(WPU_S1F_OP_GFX_DESTROY, d, 8u, g_out, sizeof g_out,
                    &n, &res);
        CHECK(res == 0u);
        wl = pb_wire(w, 43u, custom, 5, 7, 9, 15);
        expect_async_err(WPU_S1F_OP_GFX_DRAW_WIRE, w, wl,
                         WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
        expect_done(WPU_S1F_OP_GFX_MESH_CREATE, p, 20u,
                    g_out, sizeof g_out, &n, &res);
        CHECK(res != 0u && res != custom);
    }
}

static void test_scene_dual_page_fifo(void)
{
    uint8_t p[16];
    uint16_t n, flen;
    uint32_t res;
    uint32_t owner = 7u;
    uint32_t cube, torus, maze;
    uint32_t mc, mt, mm;
    unsigned frame, mode;

    reset_plane();
    wpu_gfx_init(&g_mirror);
    cube = cmd_builtin(owner, 0u);
    torus = cmd_builtin(owner, 2u);
    maze = cmd_builtin(owner, 4u);
    {
        uint32_t mh;
        static const int8_t seed_v[1][3] = { { 0, 0, 0 } };

        CHECK(wpu_gfx_builtin_mesh(&g_mirror, owner, 0u, &mc) == WPU_GFX_OK);
        CHECK(wpu_gfx_builtin_mesh(&g_mirror, owner, 2u, &mt) == WPU_GFX_OK);
        CHECK(wpu_gfx_mesh_create(&g_mirror, owner, seed_v, 1u,
                                  NULL, 0u, NULL, 0u, &mm) == WPU_GFX_OK);
        (void)mh;
        CHECK(mc == cube && mt == torus && mm == maze);
    }
    memset(g_pages, 0xA5, sizeof g_pages);
    for (frame = 0; frame < 12u; frame++) {
        uint8_t page = (uint8_t)(frame & 1u);
        uint8_t bg = (uint8_t)(frame & 3u);
        uint8_t ax = (uint8_t)(frame * 17u + 3u);
        uint8_t ay = (uint8_t)(frame * 9u + 11u);
        uint8_t az = (uint8_t)(frame * 5u + 1u);
        uint8_t color = (uint8_t)(8u + (frame % 8u));
        uint8_t mode = (uint8_t)(frame & 1u);

        cmd_begin(bg, (uint8_t)frame);
        wpu_gfx_clear(&g_mirror, bg);
        if ((frame & 2u) != 0u) {
            cmd_draw_wire(owner, maze, ax, ay, az, color);
            wpu_gfx_render_maze(&g_mirror, (uint8_t)frame);
        }
        cmd_draw_wire(owner, torus, ax, ay, az, color);
        wpu_gfx_draw_wireframe(&g_mirror, owner, torus, ax, ay, az, color);
        cmd_draw_solid(owner, cube, ax, ay, az, color, mode);
        wpu_gfx_draw_solid(&g_mirror, owner, cube, ax, ay, az, color,
                           mode);
        flen = cmd_flush(page, 4u, 0u, &res);
        CHECK(flen > 0u && (size_t)flen <= sizeof g_out);
        {
            int covered = validate_span_wire(g_out, flen);
            CHECK(covered > 0);
            if (frame < 2u)
                CHECK(covered == 7680);
            apply_and_commit(page, flen);
        }
        if (frame < 2u)
            CHECK(flen == 8452u); /* full resync on first flush per page */
        wpu_gfx_encode_hgr(&g_mirror, g_expect);
        CHECK(test_page_visible_matches(g_pages[page], g_expect));
        CHECK(test_page_holes_match(g_pages[page], 0xA5u));
        /* Drained FIFO reads must not return stale bytes. */
        CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    }
    /* Last frame was flushed to Page 2 (page=1): identical reflush emits
     * no spans and publishes no bytes; Page 1 differs from its N-2 shadow. */
    flen = cmd_flush(1u, 4u, 0u, &res);
    CHECK(flen == 0u && res == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen > 0u && flen < 8452u);
    apply_and_commit(0, flen);
    wpu_gfx_encode_hgr(&g_mirror, g_expect);
    CHECK(test_page_visible_matches(g_pages[0], g_expect));

    /* Invalidation scopes: single-page full resync clears stale trail,
     * other page stays valid (no spans), all-pages resyncs both. */
    memset(g_pages[0], 0x5Au, WPU_GFX_HGR_BYTES);
    cmd_invalidate(0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] != 0u);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u && validate_span_wire(g_out, flen) == 7680);
    apply_and_commit(0, flen);
    CHECK(test_page_visible_matches(g_pages[0], g_expect));
    flen = cmd_flush(1u, 4u, 0u, &res);
    CHECK(flen == 0u);
    cmd_invalidate(2u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 0u);
    flen = cmd_flush(1u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    apply_and_commit(1, flen);
    CHECK(test_page_visible_matches(g_pages[1], g_expect));
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    apply_and_commit(0, flen);
    CHECK(test_page_visible_matches(g_pages[0], g_expect));

    /* Span mode sweep (gap 0..6 + whole_row) on real dirty diffs:
     * every mode reconstructs both pages bit-exact and stays in buffer. */
    for (mode = 0; mode < 8u; mode++) {
        uint8_t gap = (uint8_t)(mode < 7u ? mode : 4u);
        uint8_t whole = (uint8_t)(mode == 7u ? 1u : 0u);
        uint8_t ax = (uint8_t)(mode * 23u + 7u);
        uint8_t ay = (uint8_t)(mode * 13u + 3u);
        uint8_t az = (uint8_t)(mode * 11u + 5u);
        uint8_t bg = (uint8_t)(mode & 1u);

        cmd_begin(bg, (uint8_t)mode);
        wpu_gfx_clear(&g_mirror, bg);
        cmd_draw_wire(owner, torus, ax, ay, az, (uint8_t)(8u + (mode % 7u)));
        wpu_gfx_draw_wireframe(&g_mirror, owner, torus, ax, ay, az,
                               (uint8_t)(8u + (mode % 7u)));
        flen = cmd_flush(0u, gap, whole, &res);
        CHECK(flen > 0u && (size_t)flen <= WPU_GFX_SLOT1_OUT_MAX);
        CHECK(validate_span_wire(g_out, flen) > 0);
        apply_and_commit(0, flen);
        wpu_gfx_encode_hgr(&g_mirror, g_expect);
        CHECK(test_page_visible_matches(g_pages[0], g_expect));
        printf("GFX_SPAN_MODE gap=%u whole=%u bytes=%u\n",
               (unsigned)gap, (unsigned)whole, (unsigned)flen);
    }
    /* Checked malformed wire rejection on apply_spans negative control. */
    {
        uint8_t bad[5] = { 0, 0, 40, 1, 0 };
        uint8_t dst[8];
        CHECK(wpu_gfx_apply_spans(dst, sizeof dst, 40u, bad, sizeof bad) < 0);
    }
    (void)n;
    (void)p;
}

/* A2-4299 GFX-01: multiple simultaneous maze handles each render maze
 * geometry; destroy/owner_cleanup clear only their own slot bits so a
 * same-slot non-maze replacement renders as its new mesh kind. */
static void test_maze_multi_handle_mask(void)
{
    static const struct {
        uint8_t frame, ax, ay, az, color, page;
    } draws[3] = {
        { 2u, 5u, 7u, 9u, 10u, 0u },
        { 4u, 11u, 13u, 15u, 12u, 1u },
        { 6u, 17u, 19u, 21u, 14u, 0u }
    };
    uint8_t p[16], q[8];
    uint16_t n = 0, flen;
    uint32_t res;
    uint32_t h1, h2, h3, h4, h5, mirror_cube61 = 0u, mirror_cube60 = 0u;
    uint32_t handles[3];
    uint32_t owners[3] = { 60u, 61u, 60u };
    unsigned k;

    reset_plane();
    wpu_gfx_init(&g_mirror);
    memset(g_pages, 0xA5, sizeof g_pages);
    h1 = cmd_builtin(60u, 4u);
    h2 = cmd_builtin(61u, 4u);
    h3 = cmd_builtin(60u, 4u);
    CHECK(WPU_GFX_HANDLE_SLOT(h1) != WPU_GFX_HANDLE_SLOT(h2));
    CHECK(WPU_GFX_HANDLE_SLOT(h1) != WPU_GFX_HANDLE_SLOT(h3));
    CHECK(WPU_GFX_HANDLE_SLOT(h2) != WPU_GFX_HANDLE_SLOT(h3));
    CHECK(wpu_gfx_builtin_mesh(&g_mirror, 61u, 0u, &mirror_cube61) ==
          WPU_GFX_OK);
    CHECK(wpu_gfx_builtin_mesh(&g_mirror, 60u, 0u, &mirror_cube60) ==
          WPU_GFX_OK);
    handles[0] = h1;
    handles[1] = h2;
    handles[2] = h3;

    for (k = 0u; k < 3u; k++) {
        cmd_begin(0u, draws[k].frame);
        cmd_draw_wire(owners[k], handles[k], draws[k].ax, draws[k].ay,
                      draws[k].az, draws[k].color);
        flen = cmd_flush(draws[k].page, 4u, 0u, &res);
        CHECK(flen > 0u && (size_t)flen <= sizeof g_out);
        CHECK(validate_span_wire(g_out, flen) > 0);
        apply_and_commit(draws[k].page, flen);
        wpu_gfx_clear(&g_mirror, 0u);
        wpu_gfx_render_maze(&g_mirror, draws[k].frame);
        wpu_gfx_encode_hgr(&g_mirror, g_expect);
        CHECK(test_page_visible_matches(g_pages[draws[k].page], g_expect));
    }

    /* Destroy one maze: stale for draw, and a cube reusing its slot must
     * render cube geometry (slot bit cleared), while h1/h3 stay mazes. */
    wr32(q, 61u);
    wr32(q + 4, h2);
    expect_done(WPU_S1F_OP_GFX_DESTROY, q, 8u, g_out, sizeof g_out,
                &n, &res);
    CHECK(n == 0u && res == 0u);
    expect_async_err(WPU_S1F_OP_GFX_DRAW_WIRE,
                     p, pb_wire(p, 61u, h2, 1, 2, 3, 8),
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
    cmd_begin(0u, 8u);
    cmd_draw_wire(60u, h1, 9, 10, 11, 9);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen > 0u);
    apply_and_commit(0, flen);
    wpu_gfx_clear(&g_mirror, 0u);
    wpu_gfx_render_maze(&g_mirror, 8u);
    wpu_gfx_encode_hgr(&g_mirror, g_expect);
    CHECK(test_page_visible_matches(g_pages[0], g_expect));

    h4 = cmd_builtin(61u, 0u);
    CHECK(WPU_GFX_HANDLE_SLOT(h4) == WPU_GFX_HANDLE_SLOT(h2));
    cmd_begin(0u, 10u);
    cmd_draw_wire(61u, h4, 4, 6, 8, 11);
    flen = cmd_flush(1u, 4u, 0u, &res);
    CHECK(flen > 0u);
    apply_and_commit(1, flen);
    wpu_gfx_clear(&g_mirror, 0u);
    wpu_gfx_draw_wireframe(&g_mirror, 61u, mirror_cube61, 4, 6, 8, 11);
    wpu_gfx_encode_hgr(&g_mirror, g_expect);
    CHECK(test_page_visible_matches(g_pages[1], g_expect));

    /* owner_cleanup clears owner-60 maze bits without touching owner 61's
     * active cube; a new owner-60 cube in the freed slot renders as cube. */
    wpu_gfx_slot1_owner_cleanup(60u);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h1)].active == 0u);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h3)].active == 0u);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h4)].active != 0u);
    h5 = cmd_builtin(60u, 0u);
    CHECK(WPU_GFX_HANDLE_SLOT(h5) == WPU_GFX_HANDLE_SLOT(h1));
    cmd_begin(0u, 12u);
    cmd_draw_wire(60u, h5, 7, 9, 11, 10);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen > 0u);
    apply_and_commit(0, flen);
    wpu_gfx_clear(&g_mirror, 0u);
    wpu_gfx_draw_wireframe(&g_mirror, 60u, mirror_cube60, 7, 9, 11, 10);
    wpu_gfx_encode_hgr(&g_mirror, g_expect);
    CHECK(test_page_visible_matches(g_pages[0], g_expect));
    (void)n;
}

static void test_owner_cleanup(void)
{
    uint32_t h11, h12, new11;
    uint8_t p[12];
    uint16_t n = 0, flen;
    uint32_t res;

    reset_plane();
    h11 = cmd_builtin(11u, 0u);
    h12 = cmd_builtin(12u, 0u);
    cmd_begin(0u, 0u);
    cmd_draw_solid(11u, h11, 10, 20, 30, 7, 0);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    apply_and_commit(0u, flen);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 1u);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h11)].active != 0u);

    wpu_gfx_slot1_owner_cleanup(11u);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h11)].active == 0u);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h12)].active != 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 0u);
    expect_async_err(WPU_S1F_OP_GFX_DRAW_WIRE,
                     p, pb_wire(p, 11u, h11, 1, 2, 3, 4),
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
    cmd_draw_wire(12u, h12, 4, 5, 6, 8);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u); /* invalidate_all forces a clean resync */
    new11 = cmd_builtin(11u, 0u);
    CHECK(new11 != h11);
    wpu_gfx_slot1_owner_cleanup(0u); /* must be harmless no-op */
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h12)].active != 0u);
    (void)n;
}

static void drive_to_terminal(void)
{
    unsigned guard = 0;
    uint8_t st;

    do {
        if (guard++ >= 100000u) {
            CHECK(0 && "drive_to_terminal bound exceeded");
            break;
        }
        (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
        wpu_a2pico2_slot1_fast_poll(&g_fast);
        st = wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS);
    } while ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) == 0u);
}

static void test_reset_and_abort_recovery(void)
{
    uint32_t h, h2, res;
    uint16_t n = 0, flen;
    uint8_t p[16], w[12];

    /* 1. CTRL.RESET with partially drained GFX output: immediate visible
     * state cleared; Core-0 reconcile releases slots + invalidates pages. */
    reset_plane();
    h = cmd_builtin(21u, 0u);
    cmd_begin(0u, 0u);
    cmd_draw_solid(21u, h, 9, 8, 7, 5, 0);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    apply_and_commit(0u, flen);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 1u);

    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CLEAR);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_OP,
                                 WPU_S1F_OP_GFX_INFO);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENLO, 0);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_START);
    drive_to_terminal();
    CHECK((wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_DONE) != 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, 0xEu) == WPU_GFX_INFO_BYTES);
    (void)wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO);
    (void)wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO);
    (void)wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO);

    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_RESET);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, 0xEu) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, 0xFu) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    /* No pending worker job: one worker_step drains the deferred reset. */
    (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h)].active == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 0u);
    expect_async_err(WPU_S1F_OP_GFX_DRAW_WIRE,
                     p, pb_wire(p, 21u, h, 1, 1, 1, 2),
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
    /* Wait: the above plane_cmd's worker_step already reconciled. Good. */
    h2 = cmd_builtin(21u, 2u);
    CHECK(h2 != h);
    cmd_begin(0u, 1u);
    cmd_draw_wire(21u, h2, 3, 4, 5, 6);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);

    /* 2. GPIO_RESET while a GFX job is BUSY: IRQ only bumps generation /
     * queues abort; poll applies abort + request_reset; old job result is
     * never published; next command's Core-0 step reconciles reset first. */
    reset_plane();
    h = cmd_builtin(22u, 2u);
    cmd_begin(0u, 0u);
    /* Stage a solid torus DRAW_SOLID manually and START without driving. */
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CLEAR);
    {
        uint16_t len = pb_solid(p, 22u, h, 11, 13, 17, 9, 0);
        uint16_t i;
        for (i = 0; i < len; i++)
            wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_FIFO, p[i]);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_OP,
                                     WPU_S1F_OP_GFX_DRAW_SOLID);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENLO,
                                     (uint8_t)len);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENHI, 0);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                     WPU_S1F_CTRL_START);
    }
    CHECK(wpu_a2pico2_slot1_fast_busy(&g_fast));
    wpu_a2pico2_slot1_fast_irq_abort(&g_fast);
    wpu_a2pico2_slot1_fast_poll(&g_fast);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, 0xEu) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    /* A command immediately after reset must reconcile on Core 0 and
     * reject the old handle without wedging the FIFO. */
    expect_async_err(WPU_S1F_OP_GFX_DRAW_SOLID,
                     p, pb_solid(p, 22u, h, 11, 13, 17, 9, 0),
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h)].active == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    expect_done(WPU_S1F_OP_GFX_INFO, NULL, 0u, g_out, sizeof g_out,
                &n, &res);
    CHECK(res == WPU_GFX_ABI_V1 && n == WPU_GFX_INFO_BYTES);
    h2 = cmd_builtin(22u, 2u);
    CHECK(h2 != h);
    cmd_begin(0u, 2u);
    cmd_draw_wire(22u, h2, 5, 6, 7, 8);
    flen = cmd_flush(1u, 4u, 0u, &res);
    CHECK(flen == 8452u);

    /* 3. Full fast_reset hook: immediate on_reset releases slots/invalidates;
     * old handles stale, FIFO clean, new commands work. */
    reset_plane();
    h = cmd_builtin(23u, 0u);
    cmd_begin(0u, 0u);
    cmd_draw_solid(23u, h, 1, 2, 3, 4, 0);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    wpu_a2pico2_slot1_fast_reset(&g_fast);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h)].active == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u &&
          wpu_gfx_arena.hgr_shadow_valid[1] == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    expect_async_err(WPU_S1F_OP_GFX_DRAW_WIRE,
                     w, pb_wire(w, 23u, h, 3, 3, 3, 4),
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
    expect_done(WPU_S1F_OP_GFX_INFO, NULL, 0u, g_out, sizeof g_out,
                &n, &res);
    CHECK(res == WPU_GFX_ABI_V1 && n == WPU_GFX_INFO_BYTES);
}

/* A2-4299 CONC-01: per-bank GFX reset generation snapshots reconcile
 * strictly before executing post-reset jobs; a reset+handoff race can
 * never wipe new handles on the following worker step, and resets after
 * a handoff snapshot discard the old job without being swallowed. */
static void test_reset_handoff_generation(void)
{
    uint8_t p[16];
    uint16_t n = 0, flen;
    uint32_t res, h_pre, h_post, h_new;
    uint32_t g0, g_reset, w_before, snap, job_gen;
    uint8_t bank;

    reset_plane();
    CHECK(g_fast.gfx_reset_gen == 0u);
    CHECK(g_fast.gfx_seen_reset_gen == 0u);
    h_pre = cmd_builtin(71u, 0u);
    cmd_begin(0u, 0u);
    cmd_draw_solid(71u, h_pre, 10, 20, 30, 7, 0);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    apply_and_commit(0u, flen);
    CHECK(g_fast.gfx_seen_reset_gen == g_fast.gfx_reset_gen);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_pre)].active != 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 1u);

    /* 1. Reset + post-reset handoff before Core 0 picks up the job:
     * handoff snapshots the bumped generation; pickup reconciles it
     * before executing, and the new handle survives later idle steps. */
    g0 = g_fast.gfx_reset_gen;
    w_before = g_fast.w_gfx_reset_gen;
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_RESET);
    g_reset = g_fast.gfx_reset_gen;
    CHECK(g_reset != g0);
    CHECK(g_fast.gfx_seen_reset_gen == g0);
    /* Core-1 reset alone has not mutated the Core-0-owned arena. */
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_pre)].active != 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 1u);

    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_OP,
                                 WPU_S1F_OP_GFX_INFO);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENLO, 0u);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENHI, 0u);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_START);
    job_gen = g_fast.job_gen;
    CHECK(job_gen != 0u && job_gen == g_fast.generation);
    bank = g_fast.pending_bank;
    if (__atomic_load_n(&g_fast.bank_assigned_gen[0], __ATOMIC_ACQUIRE) !=
        job_gen)
        bank = 1u;
    CHECK(__atomic_load_n(&g_fast.bank_assigned_gen[bank],
                          __ATOMIC_ACQUIRE) == job_gen);
    snap = g_fast.bank_gfx_reset_gen[bank];
    CHECK(snap == g_reset);
    CHECK(g_fast.w_gfx_reset_gen == w_before);

    (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
    wpu_a2pico2_slot1_fast_poll(&g_fast);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_DONE);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, 0xEu) == WPU_GFX_INFO_BYTES);
    CHECK(g_fast.w_gfx_reset_gen == g_reset);
    CHECK(g_fast.gfx_seen_reset_gen == g_reset);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_pre)].active == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u &&
          wpu_gfx_arena.hgr_shadow_valid[1] == 0u);

    h_post = cmd_builtin(72u, 0u);
    CHECK(h_post != h_pre);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_post)].active != 0u);
    (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
    wpu_a2pico2_slot1_fast_poll(&g_fast);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_post)].active != 0u);
    CHECK(g_fast.gfx_seen_reset_gen == g_reset);
    cmd_begin(0u, 1u);
    cmd_draw_solid(72u, h_post, 5, 6, 7, 8, 0);
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);

    /* 2. Reset arrives after handoff snapshot, before pickup: the old
     * job is discarded, its bank snapshot stays at the older generation,
     * and the new live reset is applied once while idle. */
    w_before = g_fast.w_gfx_reset_gen;
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CLEAR);
    {
        uint16_t len = pb_solid(p, 72u, h_post, 1, 2, 3, 9, 0);
        uint16_t i;

        for (i = 0u; i < len; i++)
            wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_FIFO, p[i]);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_OP,
                                     WPU_S1F_OP_GFX_DRAW_SOLID);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENLO,
                                     (uint8_t)len);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENHI, 0u);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                     WPU_S1F_CTRL_START);
    }
    job_gen = g_fast.job_gen;
    CHECK(job_gen != 0u && job_gen == g_fast.generation);
    bank = g_fast.pending_bank;
    if (__atomic_load_n(&g_fast.bank_assigned_gen[0], __ATOMIC_ACQUIRE) !=
        job_gen)
        bank = 1u;
    CHECK(__atomic_load_n(&g_fast.bank_assigned_gen[bank],
                          __ATOMIC_ACQUIRE) == job_gen);
    CHECK(g_fast.bank_gfx_reset_gen[bank] == g_reset);
    wpu_a2pico2_slot1_fast_irq_abort(&g_fast);
    g0 = g_fast.gfx_reset_gen;
    CHECK(g0 != g_reset);
    CHECK(g_fast.bank_gfx_reset_gen[bank] == g_reset);
    CHECK(g_fast.w_gfx_reset_gen == w_before);

    (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
    CHECK(g_fast.gfx_seen_reset_gen == g0);
    CHECK(g_fast.w_gfx_reset_gen == w_before);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_post)].active == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    wpu_a2pico2_slot1_fast_poll(&g_fast); /* apply queued GPIO abort */
    CHECK(g_fast.status == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS) == 0u);

    h_new = cmd_builtin(73u, 0u);
    CHECK(h_new != h_post);
    (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_new)].active != 0u);
    CHECK(g_fast.w_gfx_reset_gen >= g0);
    CHECK(g_fast.gfx_seen_reset_gen >= g0);
    cmd_begin(0u, 2u);
    cmd_draw_wire(73u, h_new, 4, 5, 6, 7);
    flen = cmd_flush(1u, 4u, 0u, &res);
    CHECK(flen == 8452u);

    /* 3. Standalone generation API and legacy request/reconcile wrapper. */
    reset_plane();
    h_pre = cmd_builtin(74u, 0u);
    CHECK(wpu_gfx_slot1_reconcile_gen(0u) == 0);
    CHECK(wpu_gfx_slot1_reconcile_gen(2u) == 1);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_pre)].active == 0u);
    CHECK(wpu_gfx_slot1_reconcile_gen(2u) == 0);
    CHECK(wpu_gfx_slot1_reconcile_gen(1u) == 0);
    reset_plane();
    h_pre = cmd_builtin(74u, 0u);
    wpu_gfx_slot1_request_reset();
    CHECK(wpu_gfx_slot1_reconcile() == 1);
    CHECK(wpu_gfx_slot1_reconcile() == 0);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(h_pre)].active == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u &&
          wpu_gfx_arena.hgr_shadow_valid[1] == 0u);
    (void)n;
}

static void test_busy_ignore_and_legacy(void)
{
    uint32_t h, res;
    uint16_t n = 0, flen;
    uint8_t p[16], w[12];

    reset_plane();
    h = cmd_builtin(31u, 2u);
    cmd_begin(0u, 0u);
    /* Start a slow solid torus job and poke START/FIFO/OP while BUSY. */
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CLEAR);
    {
        uint16_t len = pb_solid(p, 31u, h, 21, 22, 23, 6, 1);
        uint16_t i;
        for (i = 0; i < len; i++)
            wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_FIFO, p[i]);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_OP,
                                     WPU_S1F_OP_GFX_DRAW_SOLID);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENLO,
                                     (uint8_t)len);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENHI, 0);
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                     WPU_S1F_CTRL_START);
    }
    CHECK(wpu_a2pico2_slot1_fast_busy(&g_fast));
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_FIFO, 0xAA);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_OP,
                                 WPU_S1F_OP_GFX_INFO);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENLO, 0);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_START);
    CHECK(wpu_a2pico2_slot1_fast_busy(&g_fast));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_BUSY);
    drive_to_terminal();
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_DONE);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, 0xEu) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);

    /* Existing CRC32 opcode still exact in the GFX-linked Slot-1 binary. */
    expect_done(WPU_S1F_OP_CRC32, (const uint8_t *)"123456789", 9u,
                g_out, sizeof g_out, &n, &res);
    CHECK(n == 4u && res == 0xCBF43926u);
    CHECK(((uint32_t)g_out[0] | ((uint32_t)g_out[1] << 8) |
           ((uint32_t)g_out[2] << 16) | ((uint32_t)g_out[3] << 24)) ==
          0xCBF43926u);
    /* End-to-end FIFO/HGR path after legacy command remains coherent. */
    flen = cmd_flush(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    (void)w; (void)h;
}

static void test_negative_controls(void)
{
    static uint8_t p[WPU_S1F_MAX_INPUT];
    uint8_t q[8];
    uint32_t h, res;
    uint16_t n = 0;

    reset_plane();
    h = cmd_builtin(51u, 0u);
    memset(p, 0, sizeof p);

    expect_sync_err(WPU_S1F_OP_GFX_INFO, p, 1u, WPU_S1F_GFX_ERR_LENGTH);
    expect_sync_err(WPU_S1F_OP_GFX_MESH_CREATE, p, 7u,
                    WPU_S1F_GFX_ERR_LENGTH);
    wr32(p, 51u); p[4] = 0u; p[7] = 0u;
    expect_sync_err(WPU_S1F_OP_GFX_MESH_CREATE, p, 8u,
                    WPU_S1F_GFX_ERR_PARAM);
    p[4] = 65u;
    expect_sync_err(WPU_S1F_OP_GFX_MESH_CREATE, p, 8u + 3u * 65u,
                    WPU_S1F_GFX_ERR_PARAM); /* len >8 but nv>max */
    p[4] = 1u; p[5] = 129u;
    expect_sync_err(WPU_S1F_OP_GFX_MESH_CREATE, p, 8u + 3u + 2u * 129u,
                    WPU_S1F_GFX_ERR_PARAM);
    p[4] = 1u; p[5] = 0u; p[6] = 0u; p[7] = 1u;
    expect_sync_err(WPU_S1F_OP_GFX_MESH_CREATE, p, 11u,
                    WPU_S1F_GFX_ERR_PARAM);
    p[7] = 0u;
    expect_sync_err(WPU_S1F_OP_GFX_MESH_CREATE, p, 12u,
                    WPU_S1F_GFX_ERR_LENGTH);
    expect_sync_err(WPU_S1F_OP_GFX_DESTROY, p, 7u,
                    WPU_S1F_GFX_ERR_LENGTH);
    wr32(p, 0u); wr32(p + 4, h);
    expect_sync_err(WPU_S1F_OP_GFX_DESTROY, p, 8u,
                    WPU_S1F_GFX_ERR_PARAM);
    wr32(p, 51u); wr32(p + 4, 0u);
    expect_sync_err(WPU_S1F_OP_GFX_DESTROY, p, 8u,
                    WPU_S1F_GFX_ERR_PARAM);
    p[0] = 0u; p[1] = 0u;
    expect_sync_err(WPU_S1F_OP_GFX_BEGIN_FRAME, p, 1u,
                    WPU_S1F_GFX_ERR_LENGTH);
    p[0] = 16u;
    expect_sync_err(WPU_S1F_OP_GFX_BEGIN_FRAME, p, 2u,
                    WPU_S1F_GFX_ERR_PARAM);
    p[0] = 0u;
    {
        uint16_t len = pb_wire(p, 51u, h, 1, 2, 3, 4);
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_WIRE, p, len - 1u,
                        WPU_S1F_GFX_ERR_LENGTH);
        p[11] = 16u;
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_WIRE, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
        wr32(p, 0u); p[11] = 4u;
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_WIRE, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
        wr32(p, 51u); wr32(p + 4, 0u);
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_WIRE, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
    }
    {
        uint16_t len = pb_solid(p, 51u, h, 1, 2, 3, 4, 0);
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_SOLID, p, len - 1u,
                        WPU_S1F_GFX_ERR_LENGTH);
        p[11] = 16u;
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_SOLID, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
        p[11] = 4u; p[12] = 2u;
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_SOLID, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
        p[12] = 0u; p[13] = 1u;
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_SOLID, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
        p[13] = 0u; wr32(p, 0u);
        expect_sync_err(WPU_S1F_OP_GFX_DRAW_SOLID, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
    }
    {
        uint16_t len = pb_flush(p, 0u, 4u, 0u);
        expect_sync_err(WPU_S1F_OP_GFX_FLUSH_HGR, p, len - 1u,
                        WPU_S1F_GFX_ERR_LENGTH);
        p[0] = 2u;
        expect_sync_err(WPU_S1F_OP_GFX_FLUSH_HGR, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
        p[0] = 0u; p[1] = 7u;
        expect_sync_err(WPU_S1F_OP_GFX_FLUSH_HGR, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
        p[1] = 4u; p[2] = 2u;
        expect_sync_err(WPU_S1F_OP_GFX_FLUSH_HGR, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
        p[2] = 0u; p[3] = 2u;
        expect_sync_err(WPU_S1F_OP_GFX_FLUSH_HGR, p, len,
                        WPU_S1F_GFX_ERR_PARAM);
    }
    p[0] = 3u;
    expect_sync_err(WPU_S1F_OP_GFX_INVALIDATE, p, 1u,
                    WPU_S1F_GFX_ERR_PARAM);
    expect_sync_err(WPU_S1F_OP_GFX_INVALIDATE, p, 0u,
                    WPU_S1F_GFX_ERR_LENGTH);

    /* A2-4305 GFX_COMMIT validation and stale-without-pending result. */
    memset(p, 0, 6);
    p[0] = 0u;
    expect_sync_err(WPU_S1F_OP_GFX_COMMIT, p, 4u,
                    WPU_S1F_GFX_ERR_LENGTH);
    p[0] = 2u;
    expect_sync_err(WPU_S1F_OP_GFX_COMMIT, p, 5u,
                    WPU_S1F_GFX_ERR_PARAM);
    p[0] = 0u; wr32(p + 1, 0u);
    expect_async_err(WPU_S1F_OP_GFX_COMMIT, p, 5u,
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);

    /* Opcode map: reserved runtime block and GFX/tail reserved fail closed. */
    expect_sync_err(0x23u, NULL, 0u, WPU_S1F_GFX_ERR_UNSUPPORTED);
    expect_sync_err(0x2Fu, NULL, 0u, WPU_S1F_GFX_ERR_UNSUPPORTED);
    expect_sync_err(0x3Au, NULL, 0u, WPU_S1F_GFX_ERR_UNSUPPORTED);
    expect_sync_err(0x3Fu, NULL, 0u, WPU_S1F_GFX_ERR_UNSUPPORTED);
    expect_sync_err(0x40u, NULL, 0u, WPU_S1F_GFX_ERR_UNSUPPORTED);
    expect_sync_err(0xFFu, NULL, 0u, WPU_S1F_GFX_ERR_UNSUPPORTED);
    expect_sync_err(0x09u, NULL, 0u, WPU_S1F_ERR_NO_OP);

    /* Async validation failures publish raw core status in RESULT and
     * leave no partial output; subsequent valid command still works. */
    memset(q, 0, 8);
    wr32(q, 51u);
    wr32(q + 4, h + 0x100u);
    expect_async_err(WPU_S1F_OP_GFX_DESTROY, q, 8u,
                     WPU_S1F_GFX_ERR_STALE, WPU_GFX_ERR_STALE);
    expect_done(WPU_S1F_OP_GFX_INFO, NULL, 0u, g_out, sizeof g_out,
                &n, &res);
    CHECK(res == WPU_GFX_ABI_V1 && n == WPU_GFX_INFO_BYTES);
}

static void test_hal_binding(void)
{
    wpu_gfx_hal_t *hal;
    wpu_gfx_slot1_reply_t r;
    uint8_t p[14];
    uint8_t tiny[4] = { 0x11, 0x22, 0x33, 0x44 };
    static uint8_t hout[WPU_GFX_SLOT1_OUT_MAX];
    size_t needed = 0u, fn;
    uint32_t handle;
    uint32_t seq;

    reset_plane();
    hal = wpu_gfx_slot1_hal();
    CHECK(hal != NULL);
    CHECK(hal->board == WPU_GFX_BOARD_A2PICO2_SLOT1);
    CHECK((hal->caps & (WPU_GFX_HAL_CAP_ASYNC_SUBMIT |
                        WPU_GFX_HAL_CAP_POLL |
                        WPU_GFX_HAL_CAP_BURST_FIFO)) ==
          (WPU_GFX_HAL_CAP_ASYNC_SUBMIT | WPU_GFX_HAL_CAP_POLL |
           WPU_GFX_HAL_CAP_BURST_FIFO));
    CHECK((hal->caps & (WPU_GFX_HAL_CAP_IRQ | WPU_GFX_HAL_CAP_EVENT)) == 0u);
    CHECK(hal->max_burst_bytes == WPU_GFX_SLOT1_OUT_MAX);
    CHECK(hal->bytes_per_us_x1000 == 0u);
    CHECK(hal->ctx != NULL && hal->submit != NULL && hal->poll != NULL &&
          hal->cancel != NULL);
    CHECK(hal->submit(hal, NULL, 0u, 1u) == WPU_GFX_SUBMIT_ERR);
    CHECK(hal->submit(hal, wpu_gfx_slot1_out,
                      WPU_GFX_SLOT1_OUT_MAX + 1u, 1u) ==
          WPU_GFX_SUBMIT_ERR);
    CHECK(hal->submit(hal, tiny, sizeof tiny, 55u) == WPU_GFX_SUBMIT_OK);
    CHECK(hal->poll(hal, 55u) == WPU_GFX_POLL_DONE);
    CHECK(hal->poll(hal, 0u) == WPU_GFX_POLL_DONE);
    CHECK(hal->poll(hal, 56u) == WPU_GFX_POLL_PENDING);
    CHECK(memcmp(wpu_gfx_slot1_out, tiny, sizeof tiny) == 0);
    hal->cancel(hal, 55u);
    CHECK(hal->poll(hal, 55u) == WPU_GFX_POLL_PENDING);

    /* Direct bridge exec for INFO/mesh/draw, then core flush through the
     * bound HAL: submit/poll/cancel and static wire buffer copy. */
    CHECK(wpu_gfx_slot1_exec(WPU_S1F_OP_GFX_INFO, NULL, 0u, NULL) ==
          WPU_S1F_GFX_ERR_PARAM);
    CHECK(wpu_gfx_slot1_exec(WPU_S1F_OP_GFX_INFO, NULL, 0u, &r) == 0u);
    CHECK(r.result == WPU_GFX_ABI_V1 && r.out == wpu_gfx_slot1_out &&
          r.out_active != 0u && r.out_len == WPU_GFX_INFO_BYTES);
    CHECK(wpu_gfx_slot1_exec(WPU_S1F_OP_GFX_INFO,
                             wpu_gfx_slot1_out, 4097u, &r) ==
          WPU_S1F_ERR_TOO_BIG);
    {
        uint8_t b[8];
        uint16_t len = pb_builtin(b, 5u, 0u);
        CHECK(wpu_gfx_slot1_exec(WPU_S1F_OP_GFX_MESH_BUILTIN, b, len, &r) ==
              0u);
        handle = r.result;
        CHECK(handle != 0u);
    }
    {
        uint8_t b[2];
        uint16_t len = pb_begin(b, 0u, 0u);
        CHECK(wpu_gfx_slot1_exec(WPU_S1F_OP_GFX_BEGIN_FRAME, b, len, &r) == 0u);
    }
    {
        uint16_t len = pb_solid(p, 5u, handle, 7, 11, 13, 6, 0);
        CHECK(wpu_gfx_slot1_exec(WPU_S1F_OP_GFX_DRAW_SOLID, p, len, &r) == 0u);
    }
    CHECK(wpu_gfx_set_span_mode(&wpu_gfx_arena, 4u, 0) == WPU_GFX_OK);
    fn = wpu_gfx_flush_page(&wpu_gfx_arena, hal, 0u, hout, sizeof hout,
                            &needed);
    CHECK(fn > 0u && fn == needed && fn == 8452u &&
          fn <= WPU_GFX_SLOT1_OUT_MAX);
    /* Deferred commit: flush stages pending only; poll stays PENDING and
     * a direct submit while pending returns BUSY (HAL contract). */
    CHECK(wpu_gfx_has_pending(&wpu_gfx_arena) &&
          wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    seq = wpu_gfx_arena.seq;
    CHECK(seq != 0u && hal->poll(hal, seq) == WPU_GFX_POLL_PENDING &&
          hal->poll(hal, 0u) == WPU_GFX_POLL_PENDING);
    CHECK(hal->submit(hal, tiny, sizeof tiny, seq + 1u) ==
          WPU_GFX_SUBMIT_BUSY);
    CHECK(memcmp(wpu_gfx_slot1_out, hout, fn) == 0);
    {
        uint8_t cp[5];
        cp[0] = 0u;
        wr32(cp + 1, seq);
        CHECK(wpu_gfx_slot1_exec(WPU_S1F_OP_GFX_COMMIT, cp, 5u, &r) == 0u);
        CHECK(r.result == 0u && r.out_active == 0u && r.out_len == 0u);
    }
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena) &&
          wpu_gfx_arena.hgr_shadow_valid[0] == 1u &&
          hal->poll(hal, seq) == WPU_GFX_POLL_DONE &&
          hal->poll(hal, seq + 1u) == WPU_GFX_POLL_PENDING);
    hal->cancel(hal, seq);
    CHECK(hal->poll(hal, seq) == WPU_GFX_POLL_PENDING);
    /* Invalid flush still returns 0 needed=0 (capability contract). */
    CHECK(wpu_gfx_flush_page(&wpu_gfx_arena, hal, 2u, hout, sizeof hout,
                             &needed) == 0u && needed == 0u);
}

int main(void)
{
    test_info_and_caps();
    test_mesh_lifecycle_and_errors();
    test_scene_dual_page_fifo();
    test_maze_multi_handle_mask();
    test_owner_cleanup();
    test_reset_and_abort_recovery();
    test_reset_handoff_generation();
    test_busy_ignore_and_legacy();
    test_negative_controls();
    test_hal_binding();
    printf("test_wpu_a2pico2_slot1_gfx: %d checks, %d failures\n",
           checks, failures);
    return failures == 0 ? 0 : 1;
}

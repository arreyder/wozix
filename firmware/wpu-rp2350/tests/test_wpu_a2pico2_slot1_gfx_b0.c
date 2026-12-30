/* test_wpu_a2pico2_slot1_gfx_b0.c - A2-4305/A2-4308 closed-loop host
 * qualification for the GFX B0 contract (gh#118/gh#99/gh#110).
 *
 * HOST only, deterministic plain + ASan/UBSan. Drives the REAL path:
 *   wpu_gfx_core -> Slot-1 fast plane (wpu_a2pico2_slot1_fast +
 *   wpu_a2pico2_slot1_gfx) -> RX FIFO byte drain -> apps/maux/woz_hgr.h
 *   woz_hgr_blit_spans_ram -> full 8,192-byte HGR page verification.
 * Covers wireframe-torus32, solid-torus32, solid-cube and maze across
 * 64 frames each (32 per HGR page), all 512 screen-hole sentinels, and
 * x=0/6/7/255/256/279 marker pixels, plus the five A2-4305 fault cases:
 * partial FIFO drain, busy CTRL.CANCEL before publication, foreign CRC32
 * START mid-drain, owner teardown, and malformed span headers.
 * Zero hardware, zero kernel bytes, zero MAME. */
#include "wpu_a2pico2_slot1_fast.h"
#include "wpu_a2pico2_slot1_gfx.h"
#include "woz_hgr.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static wpu_a2pico2_slot1_fast_t g_fast;
static wpu_gfx_ctx_t g_mirror;
static uint8_t g_pages[WPU_GFX_HGR_PAGES][WPU_GFX_HGR_BYTES];
static uint8_t g_vis[WPU_GFX_HGR_BYTES];
static uint8_t g_expected[WPU_GFX_HGR_BYTES];
static uint8_t g_visible_mask[WPU_GFX_HGR_BYTES];
static uint8_t g_wire[WPU_GFX_SLOT1_OUT_MAX];

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint8_t sentinel_byte(size_t i)
{
    /* Screen-hole sentinel contract: 0xA5 ^ off_lo (512 hole bytes). */
    return (uint8_t)(0xA5u ^ (uint8_t)(i & 0xFFu));
}

static void fill_sentinel(uint8_t *page)
{
    size_t i;
    for (i = 0; i < WPU_GFX_HGR_BYTES; i++)
        page[i] = sentinel_byte(i);
}

static void build_visible_mask(void)
{
    uint32_t y;
    memset(g_visible_mask, 0, sizeof g_visible_mask);
    for (y = 0u; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t off = woz_hgr_row_off[y];
        memset(g_visible_mask + off, 1, WPU_GFX_HGR_ROW_BYTES);
    }
}

static void build_expected_page(const uint8_t *vis, uint8_t *expected)
{
    uint32_t y;
    fill_sentinel(expected);
    for (y = 0u; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t off = woz_hgr_row_off[y];
        memcpy(expected + off, vis + off, WPU_GFX_HGR_ROW_BYTES);
    }
}

static size_t check_holes_and_markers(const uint8_t *page,
                                      const uint8_t *expected)
{
    static const uint16_t xs[6] = { 0u, 6u, 7u, 255u, 256u, 279u };
    size_t holes = 0, markers = 0;
    size_t i;
    uint32_t y;
    unsigned k;

    for (i = 0; i < WPU_GFX_HGR_BYTES; i++) {
        if (!g_visible_mask[i]) {
            holes++;
            CHECK(page[i] == sentinel_byte(i));
        }
    }
    for (y = 0u; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t off = woz_hgr_row_off[y];
        for (k = 0u; k < 6u; k++) {
            uint16_t x = xs[k];
            size_t idx = (size_t)off + woz_hgr_x_byte[x];
            uint8_t bit = woz_hgr_x_bit[x];
            CHECK((page[idx] & bit) == (expected[idx] & bit));
            markers++;
        }
    }
    CHECK(markers == (size_t)WPU_GFX_HGR_SCANLINES * 6u);
    return holes;
}

static int validate_wire(const uint8_t *sp, size_t len, int *eof_out,
                         size_t *payload_out)
{
    size_t off = 0u, bytes = 0u;
    int eof = 0;

    while (off < len) {
        uint16_t row;
        uint8_t boff, clen;

        if (len - off < WPU_GFX_SPAN_HDR)
            return -1;
        row = (uint16_t)(sp[off] | ((uint16_t)sp[off + 1u] << 8));
        boff = sp[off + 2u];
        clen = sp[off + 3u];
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
    if (eof_out)
        *eof_out = eof;
    if (payload_out)
        *payload_out = bytes;
    if (!eof || off != len || bytes == 0u ||
        bytes > (size_t)WPU_GFX_HGR_SCANLINES * WPU_GFX_HGR_ROW_BYTES)
        return -1;
    return 0;
}

static void reset_plane(void)
{
    wpu_gfx_slot1_init();
    wpu_a2pico2_slot1_fast_reset(&g_fast);
    wpu_gfx_init(&g_mirror);
    build_visible_mask();
}

static uint8_t finish_cmd(uint16_t *out_len, uint32_t *result)
{
    uint8_t st;
    unsigned guard = 0;

    st = wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS);
    while ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) == 0u &&
           (st & WPU_S1F_STATUS_BUSY) != 0u) {
        if (guard++ >= 100000u) {
            CHECK(0 && "gfx command worker bound exceeded");
            break;
        }
        (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
        wpu_a2pico2_slot1_fast_poll(&g_fast);
        st = wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS);
    }
    st = wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS);
    if (result != NULL) {
        *result = (uint32_t)wpu_a2pico2_slot1_fast_read(
                      &g_fast, WPU_S1F_REG_RES0) |
                  ((uint32_t)wpu_a2pico2_slot1_fast_read(&g_fast, 0xBu) << 8) |
                  ((uint32_t)wpu_a2pico2_slot1_fast_read(&g_fast, 0xCu) << 16) |
                  ((uint32_t)wpu_a2pico2_slot1_fast_read(&g_fast, 0xDu) << 24);
    }
    if (out_len != NULL) {
        *out_len = (uint16_t)(
            wpu_a2pico2_slot1_fast_read(&g_fast, 0xEu) |
            ((uint16_t)wpu_a2pico2_slot1_fast_read(&g_fast, 0xFu) << 8));
    }
    return st;
}

static void stage_start(uint8_t op, const uint8_t *payload, uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++)
        wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_LENHI,
                                 (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_START);
}

static uint8_t start_cmd(uint8_t op, const uint8_t *payload, uint16_t len,
                         uint16_t *out_len, uint32_t *result)
{
    stage_start(op, payload, len);
    return finish_cmd(out_len, result);
}

static void expect_ok(uint8_t op, const uint8_t *payload, uint16_t len,
                      uint32_t *result)
{
    uint16_t n = 0u;
    uint32_t res = 0u;
    uint8_t st = start_cmd(op, payload, len, &n, &res);
    CHECK(st == WPU_S1F_STATUS_DONE);
    CHECK(n == 0u);
    if (result != NULL)
        *result = res;
    else
        CHECK(res == 0u);
}

static uint32_t cmd_builtin(uint32_t owner, uint8_t mesh_id)
{
    uint8_t p[8];
    uint32_t res = 0u;
    memset(p, 0, sizeof p);
    wr32(p, owner);
    p[4] = mesh_id;
    expect_ok(WPU_S1F_OP_GFX_MESH_BUILTIN, p, 8u, &res);
    CHECK(res != 0u && (res >> 28) == WPU_GFX_KIND_MESH);
    return res;
}

static void cmd_begin(uint8_t bg, uint8_t frame)
{
    uint8_t p[2];
    p[0] = bg;
    p[1] = frame;
    expect_ok(WPU_S1F_OP_GFX_BEGIN_FRAME, p, 2u, NULL);
}

static void cmd_draw_wire(uint32_t owner, uint32_t handle, uint8_t ax,
                          uint8_t ay, uint8_t az, uint8_t color)
{
    uint8_t p[12];
    wr32(p, owner);
    wr32(p + 4, handle);
    p[8] = ax; p[9] = ay; p[10] = az; p[11] = color;
    expect_ok(WPU_S1F_OP_GFX_DRAW_WIRE, p, 12u, NULL);
}

static void cmd_draw_solid(uint32_t owner, uint32_t handle, uint8_t ax,
                           uint8_t ay, uint8_t az, uint8_t color,
                           uint8_t mode)
{
    uint8_t p[14];
    wr32(p, owner);
    wr32(p + 4, handle);
    p[8] = ax; p[9] = ay; p[10] = az; p[11] = color;
    p[12] = mode; p[13] = 0u;
    expect_ok(WPU_S1F_OP_GFX_DRAW_SOLID, p, 14u, NULL);
}

static void drain_fifo(uint8_t *dst, uint16_t n)
{
    uint16_t i;
    for (i = 0u; i < n; i++)
        dst[i] = wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO);
}

static uint16_t flush_start(uint8_t page, uint8_t gap, uint8_t whole,
                            uint32_t *result)
{
    uint8_t p[4];
    uint16_t n = 0u;
    uint32_t res = 0u;

    p[0] = page; p[1] = gap; p[2] = whole; p[3] = 0u;
    CHECK(start_cmd(WPU_S1F_OP_GFX_FLUSH_HGR, p, 4u, &n, &res) ==
          WPU_S1F_STATUS_DONE);
    CHECK(res == n && n <= WPU_GFX_SLOT1_OUT_MAX);
    if (result != NULL)
        *result = res;
    return n;
}

static uint16_t do_flush(uint8_t page, uint8_t gap, uint8_t whole,
                         uint8_t *wire, uint32_t *result)
{
    uint16_t n = flush_start(page, gap, whole, result);

    if (n > 0u && n <= WPU_GFX_SLOT1_OUT_MAX) {
        drain_fifo(wire, n);
        CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    } else {
        CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    }
    return n;
}

static void cmd_commit(uint8_t page, uint32_t seq)
{
    uint8_t p[5];
    uint16_t n = 0u;
    uint32_t res = 0u;

    p[0] = page;
    wr32(p + 1, seq);
    CHECK(start_cmd(WPU_S1F_OP_GFX_COMMIT, p, 5u, &n, &res) ==
          WPU_S1F_STATUS_DONE);
    CHECK(n == 0u && res == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
}

typedef enum {
    SK_WIRE_TORUS = 0,
    SK_SOLID_TORUS,
    SK_SOLID_CUBE,
    SK_MAZE
} scene_kind_t;

static const char *scene_name(scene_kind_t kind)
{
    switch (kind) {
    case SK_WIRE_TORUS: return "wireframe-torus32";
    case SK_SOLID_TORUS: return "solid-torus32";
    case SK_SOLID_CUBE: return "solid-cube";
    case SK_MAZE: return "maze";
    default: return "unknown";
    }
}

static uint8_t scene_mesh_id(scene_kind_t kind)
{
    switch (kind) {
    case SK_WIRE_TORUS:
    case SK_SOLID_TORUS: return WPU_GFX_MESH_TORUS32;
    case SK_SOLID_CUBE: return WPU_GFX_MESH_CUBE;
    case SK_MAZE: return WPU_GFX_MESH_MAZE;
    default: return 0u;
    }
}

static void mirror_create_mesh(scene_kind_t kind, uint32_t owner,
                               uint32_t *handle)
{
    if (kind == SK_MAZE) {
        static const int8_t seed_v[1][3] = { { 0, 0, 0 } };
        CHECK(wpu_gfx_mesh_create(&g_mirror, owner, seed_v, 1u,
                                  NULL, 0u, NULL, 0u, handle) == WPU_GFX_OK);
    } else {
        CHECK(wpu_gfx_builtin_mesh(&g_mirror, owner, scene_mesh_id(kind),
                                   handle) == WPU_GFX_OK);
    }
}

static void draw_scene(scene_kind_t kind, uint32_t owner, uint32_t handle,
                       uint32_t mirror_handle, uint8_t frame)
{
    uint8_t bg = (uint8_t)(frame & 3u);
    uint8_t ax = (uint8_t)(frame * 17u + 3u);
    uint8_t ay = (uint8_t)(frame * 9u + 11u);
    uint8_t az = (uint8_t)(frame * 5u + 1u);
    uint8_t color = (kind == SK_SOLID_TORUS || kind == SK_SOLID_CUBE)
                        ? 15u : (uint8_t)(8u + (frame % 8u));
    uint8_t mode = (uint8_t)(frame & 1u);

    cmd_begin(bg, frame);
    wpu_gfx_clear(&g_mirror, bg);
    switch (kind) {
    case SK_WIRE_TORUS:
        cmd_draw_wire(owner, handle, ax, ay, az, color);
        wpu_gfx_draw_wireframe(&g_mirror, owner, mirror_handle,
                               ax, ay, az, color);
        break;
    case SK_SOLID_TORUS:
    case SK_SOLID_CUBE:
        cmd_draw_solid(owner, handle, ax, ay, az, color, mode);
        wpu_gfx_draw_solid(&g_mirror, owner, mirror_handle,
                           ax, ay, az, color, mode);
        break;
    case SK_MAZE:
        cmd_draw_wire(owner, handle, ax, ay, az, color);
        wpu_gfx_render_maze(&g_mirror, frame);
        break;
    default:
        break;
    }
}

static void verify_page(uint8_t page)
{
    size_t holes;

    wpu_gfx_encode_hgr(&g_mirror, g_vis);
    build_expected_page(g_vis, g_expected);
    CHECK(memcmp(g_pages[page], g_expected, WPU_GFX_HGR_BYTES) == 0);
    holes = check_holes_and_markers(g_pages[page], g_expected);
    CHECK(holes == 512u);
}

static void run_closed_loop_scene(scene_kind_t kind)
{
    uint32_t owner = 0x100u + (uint32_t)kind;
    uint32_t handle, mirror_handle = 0u;
    uint16_t flen;
    uint32_t res = 0u;
    unsigned frame, page_frames[2] = { 0u, 0u };
    unsigned full_resyncs = 0u, total_wire = 0u, total_payload = 0u;
    size_t used;

    reset_plane();
    fill_sentinel(g_pages[0]);
    fill_sentinel(g_pages[1]);
    handle = cmd_builtin(owner, scene_mesh_id(kind));
    mirror_create_mesh(kind, owner, &mirror_handle);

    for (frame = 0u; frame < 64u; frame++) {
        uint8_t page = (uint8_t)(frame & 1u);
        int eof = 0;
        size_t payload = 0u;

        draw_scene(kind, owner, handle, mirror_handle, (uint8_t)frame);
        flen = do_flush(page, 4u, 0u, g_wire, &res);
        CHECK(flen > 0u);
        CHECK(validate_wire(g_wire, flen, &eof, &payload) == 0);
        CHECK(eof == 1);
        if (flen == 8452u)
            full_resyncs++;
        if (page_frames[page] == 0u)
            CHECK(flen == 8452u && payload == 7680u);
        total_wire += flen;
        total_payload += (unsigned)payload;

        /* Real consumer path: FIFO bytes -> woz_hgr_blit_spans_ram. */
        used = 0u;
        {
            int nspans = woz_hgr_blit_spans_ram(g_pages[page], g_wire,
                                                flen, WOZ_HGR_BIT7_KEEP,
                                                &used);
            CHECK(nspans > 0 && used == (size_t)flen);
        }
        verify_page(page);
        cmd_commit(page, wpu_gfx_arena.seq);
        CHECK(wpu_gfx_arena.hgr_shadow_valid[page] == 1u);
        CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
        CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
        page_frames[page]++;
    }
    CHECK(page_frames[0] == 32u && page_frames[1] == 32u);
    printf("B0_CLOSED_LOOP scene=%s frames=64 page0_frames=%u "
           "page1_frames=%u full_resyncs=%u wire_bytes=%u payload_bytes=%u "
           "page_bytes=8192 holes=512 markers=6x192 bit_exact=1\n",
           scene_name(kind), page_frames[0], page_frames[1],
           full_resyncs, total_wire, total_payload);
    fflush(stdout);
}

static void test_fault_partial_fifo_drain(void)
{
    const uint32_t owner = 201u;
    uint32_t handle, mirror_handle = 0u;
    uint16_t flen;
    uint32_t res = 0u;
    size_t used = 0u;
    int nspans;

    reset_plane();
    fill_sentinel(g_pages[0]);
    fill_sentinel(g_pages[1]);
    handle = cmd_builtin(owner, WPU_GFX_MESH_CUBE);
    mirror_create_mesh(SK_SOLID_CUBE, owner, &mirror_handle);
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 0u);
    flen = flush_start(0u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    CHECK(flen > 300u);
    /* Drain only 300 bytes and abandon the batch without GFX_COMMIT. */
    drain_fifo(g_wire, 300u);
    CHECK(wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    CHECK(g_fast.gfx_out_active != 0u && g_fast.gfx_out_pos == 300u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) != 0u ||
          g_fast.gfx_out_pos == 301u);
    /* A following FLUSH_HGR (without CLEAR) supersedes the uncommitted
     * pending batch fail-closed: page 0 must be a full 8,452 B resync. */
    flen = do_flush(0u, 4u, 0u, g_wire, &res);
    CHECK(flen == 8452u);
    CHECK(validate_wire(g_wire, flen, NULL, NULL) == 0);
    nspans = woz_hgr_blit_spans_ram(g_pages[0], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(0u);
    cmd_commit(0u, wpu_gfx_arena.seq);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 1u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("B0_FAULT case=partial_fifo_drain partial_read=300 "
           "recovered_resync=%u stale_bytes=0 page_bytes=8192 holes=512 "
           "markers=6x192 bit_exact=1\n", (unsigned)flen);
    fflush(stdout);
}

static void test_fault_busy_cancel(void)
{
    const uint32_t owner = 202u;
    uint32_t handle, mirror_handle = 0u;
    uint16_t flen;
    uint32_t res = 0u;
    uint8_t p[5];
    uint8_t st;
    unsigned guard = 0u;
    size_t used = 0u;
    int nspans;

    reset_plane();
    fill_sentinel(g_pages[0]);
    fill_sentinel(g_pages[1]);
    handle = cmd_builtin(owner, WPU_GFX_MESH_CUBE);
    mirror_create_mesh(SK_SOLID_CUBE, owner, &mirror_handle);
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 0u);
    flen = do_flush(0u, 4u, 0u, g_wire, &res);
    CHECK(flen == 8452u);
    nspans = woz_hgr_blit_spans_ram(g_pages[0], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(0u);
    cmd_commit(0u, wpu_gfx_arena.seq);

    /* Arm a second FLUSH_HGR for Page 1 and let the Core-0 worker finish
     * it WITHOUT poll publication, then assert busy CANCEL ($04). */
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 1u);
    p[0] = 1u; p[1] = 4u; p[2] = 0u; p[3] = 0u;
    stage_start(WPU_S1F_OP_GFX_FLUSH_HGR, p, 4u);
    CHECK(wpu_a2pico2_slot1_fast_busy(&g_fast));
    while (guard++ < 100000u) {
        if (g_fast.result_gen == g_fast.job_gen && g_fast.job_gen != 0u)
            break;
        (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
    }
    CHECK(g_fast.result_gen == g_fast.job_gen && g_fast.job_gen != 0u);
    CHECK(wpu_a2pico2_slot1_fast_busy(&g_fast));
    CHECK((wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_BUSY) != 0u);
    wpu_a2pico2_slot1_fast_write(&g_fast, WPU_S1F_REG_CTRL,
                                 WPU_S1F_CTRL_CANCEL);
    wpu_a2pico2_slot1_fast_poll(&g_fast);
    st = wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_STATUS);
    CHECK(st == (uint8_t)(WPU_S1F_STATUS_ERR | WPU_RT_ERR_CANCELLED));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, 0xEu) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, 0xFu) == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);

    /* Recovery flush to the same page (now Page 1) must full-resync. */
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 2u);
    flen = do_flush(1u, 4u, 0u, g_wire, &res);
    CHECK(flen == 8452u);
    CHECK(validate_wire(g_wire, flen, NULL, NULL) == 0);
    used = 0u;
    nspans = woz_hgr_blit_spans_ram(g_pages[1], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(1u);
    cmd_commit(1u, wpu_gfx_arena.seq);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 1u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("B0_FAULT case=busy_cancel status=ERR|CANCELLED "
           "recovered_resync=%u stale_bytes=0 page_bytes=8192 holes=512 "
           "markers=6x192 bit_exact=1\n", (unsigned)flen);
    fflush(stdout);
}

static void test_fault_foreign_crc32_mid_drain(void)
{
    const uint32_t owner = 203u;
    uint8_t crc_payload[3] = { 'a', 'b', 'c' };
    uint32_t handle, mirror_handle = 0u;
    uint16_t flen, n = 0u;
    uint32_t res = 0u;
    size_t used = 0u;
    int nspans, eof = 0;
    size_t payload_bytes = 0u;

    reset_plane();
    fill_sentinel(g_pages[0]);
    fill_sentinel(g_pages[1]);
    handle = cmd_builtin(owner, WPU_GFX_MESH_CUBE);
    mirror_create_mesh(SK_SOLID_CUBE, owner, &mirror_handle);
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 0u);
    flen = do_flush(0u, 4u, 0u, g_wire, &res);
    CHECK(flen == 8452u);
    nspans = woz_hgr_blit_spans_ram(g_pages[0], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(0u);
    cmd_commit(0u, wpu_gfx_arena.seq);

    /* New full-resync frame on Page 1, drain only 100 B, then start a
     * foreign CRC32 command mid-drain (without CLEAR). */
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 1u);
    flen = flush_start(1u, 4u, 0u, &res);
    CHECK(flen == 8452u);
    drain_fifo(g_wire, 100u);
    CHECK(wpu_gfx_has_pending(&wpu_gfx_arena));
    stage_start(WPU_S1F_OP_CRC32, crc_payload, 3u);
    CHECK(finish_cmd(&n, &res) == WPU_S1F_STATUS_DONE);
    CHECK(n == 4u);
    {
        uint8_t crc_dummy[4];
        drain_fifo(crc_dummy, n);
    }
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 0u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);

    /* Recovery flush to Page 1 must be a full resync with zero stale. */
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 2u);
    flen = do_flush(1u, 4u, 0u, g_wire, &res);
    CHECK(flen == 8452u);
    CHECK(validate_wire(g_wire, flen, &eof, &payload_bytes) == 0);
    CHECK(eof == 1 && payload_bytes == 7680u);
    used = 0u;
    nspans = woz_hgr_blit_spans_ram(g_pages[1], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(1u);
    cmd_commit(1u, wpu_gfx_arena.seq);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 1u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("B0_FAULT case=foreign_crc32_mid_drain partial_read=100 "
           "foreign_op=CRC32 recovered_resync=%u stale_bytes=0 "
           "page_bytes=8192 holes=512 markers=6x192 bit_exact=1\n",
           (unsigned)flen);
    fflush(stdout);
}

static void test_fault_owner_teardown(void)
{
    const uint32_t owner_a = 204u, owner_b = 205u;
    uint32_t ha, mha = 0u, hb, mhb = 0u;
    uint16_t flen;
    uint32_t res = 0u;
    size_t used = 0u;
    int nspans;

    reset_plane();
    fill_sentinel(g_pages[0]);
    fill_sentinel(g_pages[1]);
    ha = cmd_builtin(owner_a, WPU_GFX_MESH_CUBE);
    mirror_create_mesh(SK_SOLID_CUBE, owner_a, &mha);
    draw_scene(SK_SOLID_CUBE, owner_a, ha, mha, 0u);
    flen = do_flush(0u, 4u, 0u, g_wire, &res);
    CHECK(flen == 8452u);
    drain_fifo(g_wire, 300u); /* abandon uncommitted pending page 0 */
    CHECK(wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(ha)].active != 0u);

    wpu_gfx_slot1_owner_cleanup(owner_a);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(ha)].active == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 0u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));

    /* New owner must receive full 8,452 B resyncs on both pages. */
    wpu_gfx_init(&g_mirror);
    build_visible_mask();
    hb = cmd_builtin(owner_b, WPU_GFX_MESH_CUBE);
    mirror_create_mesh(SK_SOLID_CUBE, owner_b, &mhb);
    draw_scene(SK_SOLID_CUBE, owner_b, hb, mhb, 1u);
    flen = do_flush(0u, 4u, 0u, g_wire, &res);
    CHECK(flen == 8452u);
    used = 0u;
    nspans = woz_hgr_blit_spans_ram(g_pages[0], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(0u);
    cmd_commit(0u, wpu_gfx_arena.seq);
    flen = do_flush(1u, 4u, 0u, g_wire, &res);
    CHECK(flen == 8452u);
    used = 0u;
    nspans = woz_hgr_blit_spans_ram(g_pages[1], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(1u);
    cmd_commit(1u, wpu_gfx_arena.seq);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 1u &&
          wpu_gfx_arena.hgr_shadow_valid[1] == 1u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("B0_FAULT case=owner_teardown partial_read=300 "
           "page0_resync=8452 page1_resync=8452 stale_bytes=0 "
           "page_bytes=8192 holes=512 markers=6x192 bit_exact=1\n");
    fflush(stdout);
}

static void test_fault_malformed_headers(void)
{
    static const struct {
        const char *name;
        uint8_t hdr[4];
    } cases[4] = {
        { "row191_off39_len0", { 191u, 0u, 39u, 0u } },
        { "row191_off39_len255", { 191u, 0u, 39u, 255u } },
        { "row200", { 200u, 0u, 0u, 1u } },
        { "row_hi1", { 0u, 1u, 0u, 1u } }
    };
    unsigned k;

    for (k = 0u; k < 4u; k++) {
        struct {
            uint8_t pre[64];
            uint8_t page[WPU_GFX_HGR_BYTES];
            uint8_t post[64];
        } guarded;
        uint8_t snap[WPU_GFX_HGR_BYTES];
        size_t used = 0u, i;
        int ret;

        memset(&guarded, 0x5A, sizeof guarded);
        for (i = 0u; i < WPU_GFX_HGR_BYTES; i++) {
            guarded.page[i] = sentinel_byte(i);
            snap[i] = guarded.page[i];
        }
        ret = woz_hgr_blit_spans_ram(guarded.page, cases[k].hdr, 4u,
                                     WOZ_HGR_BIT7_KEEP, &used);
        CHECK(ret == -WOZ_HGR_EINVAL);
        CHECK(memcmp(guarded.page, snap, WPU_GFX_HGR_BYTES) == 0);
        for (i = 0u; i < 64u; i++) {
            CHECK(guarded.pre[i] == 0x5Au);
            CHECK(guarded.post[i] == 0x5Au);
        }
        (void)used;
    }
    printf("B0_FAULT case=malformed_headers cases=4 err=EINVAL "
           "oob_writes=0 mutated_bytes=0\n");
    fflush(stdout);
}

int main(void)
{
    CHECK(woz_hgr_x_byte[0] == 0u && woz_hgr_x_bit[0] == 0x01u);
    CHECK(woz_hgr_x_byte[6] == 0u && woz_hgr_x_bit[6] == 0x40u);
    CHECK(woz_hgr_x_byte[7] == 1u && woz_hgr_x_bit[7] == 0x01u);
    CHECK(woz_hgr_x_byte[255] == 36u && woz_hgr_x_bit[255] == 0x08u);
    CHECK(woz_hgr_x_byte[256] == 36u && woz_hgr_x_bit[256] == 0x10u);
    CHECK(woz_hgr_x_byte[279] == 39u && woz_hgr_x_bit[279] == 0x40u);

    run_closed_loop_scene(SK_WIRE_TORUS);
    run_closed_loop_scene(SK_SOLID_TORUS);
    run_closed_loop_scene(SK_SOLID_CUBE);
    run_closed_loop_scene(SK_MAZE);

    test_fault_partial_fifo_drain();
    test_fault_busy_cancel();
    test_fault_foreign_crc32_mid_drain();
    test_fault_owner_teardown();
    test_fault_malformed_headers();

    printf("test_wpu_a2pico2_slot1_gfx_b0: %d checks, %d failures\n",
           checks, failures);
    return failures == 0 ? 0 : 1;
}

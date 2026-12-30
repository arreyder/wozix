/* test_wpu_a2pico2_slot1_gfx_pg.c - A2-4318 PG closed-loop host
 * qualification for the GFX B0 contract (gh#118/gh#99/gh#110).
 *
 * HOST only, deterministic plain + ASan/UBSan. Drives the REAL path:
 *   wpu_gfx_core -> Slot-1 fast plane (wpu_a2pico2_slot1_fast +
 *   wpu_a2pico2_slot1_gfx) -> RX FIFO byte drain -> apps/maux/woz_hgr.h
 *   woz_hgr_blit_pg_ram -> full 8,192-byte HGR page verification.
 * Covers PG wire_mode=1 (frozen RUN+PAIRS) for wireframe-torus32, solid-torus32, solid-cube and maze across
 * 64 frames each (32 per HGR page), all 512 screen-hole sentinels, and
 * x=0/6/7/255/256/279 marker pixels, plus the five A2-4318 fault cases:
 * partial FIFO drain, busy CTRL.CANCEL before publication, foreign CRC32
 * START mid-drain, owner teardown, and malformed PG streams.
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
static uint8_t g_wire_mode = WPU_GFX_WIRE_PG;
#define PG_FULL_WIRE_BYTES 8385u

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
        uint8_t hdr = sp[off++];
        size_t base;

        if (hdr & 0x80u) {
            if (hdr != 0x80u || off != len)
                return -1;
            eof = 1;
            break;
        }
        if (hdr & 0x60u)
            return -1;
        base = (size_t)(hdr & 0x1Fu) * 256u;
        for (;;) {
            uint8_t cmd;
            if (off >= len)
                return -1;
            cmd = sp[off++];
            if (cmd == 0x00u)
                break;
            if (cmd >= 0x01u && cmd <= WPU_GFX_PG_MAX_RUN) {
                uint32_t k = cmd, y, t;
                if (off >= len)
                    return -1;
                y = sp[off++];
                if (k < WPU_GFX_PG_RUN_MIN || y + k > 256u ||
                    base + y + k > WPU_GFX_HGR_BYTES)
                    return -1;
                for (t = 0u; t < k; t++)
                    if (((y + t) & 0x7Fu) >= 0x78u)
                        return -1;
                if (off + k > len)
                    return -1;
                off += k;
                bytes += k;
            } else if (cmd >= 0x81u &&
                       cmd <= (uint8_t)(0x80u | WPU_GFX_PG_MAX_PAIRS)) {
                uint32_t n = cmd & 0x7Fu, t;
                if (off + (size_t)n * 2u > len)
                    return -1;
                for (t = 0u; t < n; t++) {
                    uint32_t y = sp[off + t * 2u];
                    if ((y & 0x7Fu) >= 0x78u ||
                        base + y >= WPU_GFX_HGR_BYTES)
                        return -1;
                }
                off += (size_t)n * 2u;
                bytes += n;
            } else {
                return -1;
            }
        }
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
    g_wire_mode = WPU_GFX_WIRE_PG;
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

    p[0] = page; p[1] = gap; p[2] = whole; p[3] = g_wire_mode;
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
        if (flen == PG_FULL_WIRE_BYTES)
            full_resyncs++;
        if (page_frames[page] == 0u)
            CHECK(flen == PG_FULL_WIRE_BYTES && payload == 7680u);
        total_wire += flen;
        total_payload += (unsigned)payload;

        /* Real consumer path: FIFO bytes -> woz_hgr_blit_pg_ram. */
        used = 0u;
        {
            int nspans = woz_hgr_blit_pg_ram(g_pages[page], g_wire,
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
    printf("PG_CLOSED_LOOP scene=%s frames=64 page0_frames=%u "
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
    CHECK(flen == PG_FULL_WIRE_BYTES);
    CHECK(flen > 300u);
    /* Drain only 300 bytes and abandon the batch without GFX_COMMIT. */
    drain_fifo(g_wire, 300u);
    CHECK(wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    CHECK(g_fast.gfx_out_active != 0u && g_fast.gfx_out_pos == 300u);
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) != 0u ||
          g_fast.gfx_out_pos == 301u);
    /* A following FLUSH_HGR (without CLEAR) supersedes the uncommitted
     * pending batch fail-closed: page 0 must be a full PG PG full resync. */
    flen = do_flush(0u, 4u, 0u, g_wire, &res);
    CHECK(flen == PG_FULL_WIRE_BYTES);
    CHECK(validate_wire(g_wire, flen, NULL, NULL) == 0);
    nspans = woz_hgr_blit_pg_ram(g_pages[0], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(0u);
    cmd_commit(0u, wpu_gfx_arena.seq);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 1u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("PG_FAULT case=partial_fifo_drain partial_read=300 "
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
    CHECK(flen == PG_FULL_WIRE_BYTES);
    nspans = woz_hgr_blit_pg_ram(g_pages[0], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(0u);
    cmd_commit(0u, wpu_gfx_arena.seq);

    /* Arm a second FLUSH_HGR for Page 1 in the active PG wire mode and let
     * the Core-0 worker finish it WITHOUT poll publication, then assert
     * busy CANCEL ($04). */
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 1u);
    p[0] = 1u; p[1] = 4u; p[2] = 0u; p[3] = g_wire_mode;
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
    CHECK(flen == PG_FULL_WIRE_BYTES);
    CHECK(validate_wire(g_wire, flen, NULL, NULL) == 0);
    used = 0u;
    nspans = woz_hgr_blit_pg_ram(g_pages[1], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(1u);
    cmd_commit(1u, wpu_gfx_arena.seq);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 1u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("PG_FAULT case=busy_cancel status=ERR|CANCELLED "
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
    CHECK(flen == PG_FULL_WIRE_BYTES);
    nspans = woz_hgr_blit_pg_ram(g_pages[0], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(0u);
    cmd_commit(0u, wpu_gfx_arena.seq);

    /* New full-resync frame on Page 1, drain only 100 B, then start a
     * foreign CRC32 command mid-drain (without CLEAR). */
    draw_scene(SK_SOLID_CUBE, owner, handle, mirror_handle, 1u);
    flen = flush_start(1u, 4u, 0u, &res);
    CHECK(flen == PG_FULL_WIRE_BYTES);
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
    CHECK(flen == PG_FULL_WIRE_BYTES);
    CHECK(validate_wire(g_wire, flen, &eof, &payload_bytes) == 0);
    CHECK(eof == 1 && payload_bytes == 7680u);
    used = 0u;
    nspans = woz_hgr_blit_pg_ram(g_pages[1], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(1u);
    cmd_commit(1u, wpu_gfx_arena.seq);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 1u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("PG_FAULT case=foreign_crc32_mid_drain partial_read=100 "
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
    flen = flush_start(0u, 4u, 0u, &res);
    CHECK(flen == PG_FULL_WIRE_BYTES);
    CHECK(flen > 300u);
    drain_fifo(g_wire, 300u); /* partial drain; abandon uncommitted pending page 0 */
    CHECK(g_fast.gfx_out_active != 0u && g_fast.gfx_out_pos == 300u);
    CHECK(wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(ha)].active != 0u);

    wpu_gfx_slot1_owner_cleanup(owner_a);
    CHECK(wpu_gfx_arena.slots[WPU_GFX_HANDLE_SLOT(ha)].active == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 0u);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[1] == 0u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));

    /* New owner must receive full PG PG full resyncs on both pages. */
    wpu_gfx_init(&g_mirror);
    build_visible_mask();
    hb = cmd_builtin(owner_b, WPU_GFX_MESH_CUBE);
    mirror_create_mesh(SK_SOLID_CUBE, owner_b, &mhb);
    draw_scene(SK_SOLID_CUBE, owner_b, hb, mhb, 1u);
    flen = do_flush(0u, 4u, 0u, g_wire, &res);
    CHECK(flen == PG_FULL_WIRE_BYTES);
    used = 0u;
    nspans = woz_hgr_blit_pg_ram(g_pages[0], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(0u);
    cmd_commit(0u, wpu_gfx_arena.seq);
    flen = do_flush(1u, 4u, 0u, g_wire, &res);
    CHECK(flen == PG_FULL_WIRE_BYTES);
    used = 0u;
    nspans = woz_hgr_blit_pg_ram(g_pages[1], g_wire, flen,
                                    WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nspans > 0 && used == (size_t)flen);
    verify_page(1u);
    cmd_commit(1u, wpu_gfx_arena.seq);
    CHECK(wpu_gfx_arena.hgr_shadow_valid[0] == 1u &&
          wpu_gfx_arena.hgr_shadow_valid[1] == 1u);
    CHECK(!wpu_gfx_has_pending(&wpu_gfx_arena));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("PG_FAULT case=owner_teardown partial_read=300 "
           "page0_resync=%u page1_resync=%u stale_bytes=0 "
           "page_bytes=8192 holes=512 markers=6x192 bit_exact=1\n",
           (unsigned)PG_FULL_WIRE_BYTES, (unsigned)PG_FULL_WIRE_BYTES);
    fflush(stdout);
}

static void test_info_and_wire_mode(void)
{
    uint8_t info[WPU_GFX_INFO_BYTES];
    uint16_t n = 0u;
    uint32_t res = 0u;
    uint8_t p[4];
    uint8_t st;

    reset_plane();
    stage_start(WPU_S1F_OP_GFX_INFO, NULL, 0u);
    st = finish_cmd(&n, &res);
    CHECK(st == WPU_S1F_STATUS_DONE);
    CHECK(n == WPU_GFX_INFO_BYTES && res == WPU_GFX_ABI_V1);
    drain_fifo(info, n);
    CHECK((info[WPU_GFX_INFO_OFF_FLAGS] & WPU_GFX_INFO_FLAG_PG_STREAM) != 0u);
    p[0] = 0u; p[1] = 4u; p[2] = 0u; p[3] = 2u;
    stage_start(WPU_S1F_OP_GFX_FLUSH_HGR, p, 4u);
    st = finish_cmd(&n, &res);
    CHECK(st == (uint8_t)(WPU_S1F_STATUS_ERR | WPU_S1F_GFX_ERR_PARAM));
    CHECK(wpu_a2pico2_slot1_fast_read(&g_fast, WPU_S1F_REG_FIFO) == 0u);
    printf("PG_FAULT case=invalid_wire_mode status=ERR|PARAM "
           "info_pg_flag=1\n");
    fflush(stdout);
}

static void test_fault_malformed_pg(void)
{
    static const uint8_t c0[] = { 0x00u, 0x19u, 0x00u, 0x80u };
    static const uint8_t c1[] = { 0x00u, 0x80u, 0x00u, 0x80u };
    static const uint8_t c2[] = { 0x00u, 0x91u, 0x00u, 0x80u };
    static const uint8_t c3[] = { 0x40u, 0x00u, 0x80u };
    static const uint8_t c4[] = { 0x20u, 0x00u, 0x80u };
    static const uint8_t c5[] = { 0x00u, 0x01u, 0x78u, 0xAAu, 0x00u, 0x80u };
    static const uint8_t c6[] = { 0x00u, 0x81u, 0x7Fu, 0xAAu, 0x00u, 0x80u };
    static const uint8_t c7[] = { 0x00u, 0x81u, 0xF8u, 0xAAu, 0x00u, 0x80u };
    static const uint8_t c8[] = { 0x00u, 0x02u, 0x77u, 0x11u, 0x22u, 0x00u, 0x80u };
    static const uint8_t c9[] = { 0x00u, 0x02u, 0xFFu, 0x11u, 0x22u, 0x00u, 0x80u };
    static const uint8_t c10[] = { 0x00u, 0x02u, 0x00u, 0xAAu };
    static const uint8_t c11[] = { 0x00u, 0x82u, 0x00u, 0xAAu, 0x01u };
    static const uint8_t c12[] = { 0x00u, 0x00u };
    static const struct {
        const char *name;
        const uint8_t *s;
        size_t len;
        int expect;
    } cases[] = {
        { "bad_cmd_0x19", c0, sizeof c0, -WOZ_HGR_EINVAL },
        { "bad_cmd_0x80", c1, sizeof c1, -WOZ_HGR_EINVAL },
        { "bad_cmd_0x91", c2, sizeof c2, -WOZ_HGR_EINVAL },
        { "bit6_bank", c3, sizeof c3, -WOZ_HGR_EINVAL },
        { "bit5_reserved", c4, sizeof c4, -WOZ_HGR_EINVAL },
        { "hole_run", c5, sizeof c5, -WOZ_HGR_EINVAL },
        { "hole_pair_127", c6, sizeof c6, -WOZ_HGR_EINVAL },
        { "hole_pair_248", c7, sizeof c7, -WOZ_HGR_EINVAL },
        { "run_cross_hole", c8, sizeof c8, -WOZ_HGR_EINVAL },
        { "run_oob", c9, sizeof c9, -WOZ_HGR_EINVAL },
        { "truncated_run_payload", c10, sizeof c10, -WOZ_HGR_EIO },
        { "truncated_pairs", c11, sizeof c11, -WOZ_HGR_EIO },
        { "missing_eof", c12, sizeof c12, -WOZ_HGR_EIO }
    };
    unsigned k;

    for (k = 0u; k < sizeof cases / sizeof cases[0]; k++) {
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
        ret = woz_hgr_blit_pg_ram(guarded.page, cases[k].s, cases[k].len,
                                  WOZ_HGR_BIT7_KEEP, &used);
        CHECK(ret == cases[k].expect);
        CHECK(memcmp(guarded.page, snap, WPU_GFX_HGR_BYTES) == 0);
        for (i = 0u; i < 64u; i++) {
            CHECK(guarded.pre[i] == 0x5Au);
            CHECK(guarded.post[i] == 0x5Au);
        }
    }
    /* Empty stream is truncated EOF; bare 0x80 is a clean empty frame. */
    {
        uint8_t page[WPU_GFX_HGR_BYTES];
        uint8_t snap[WPU_GFX_HGR_BYTES];
        static const uint8_t eof_only[] = { 0x80u };
        size_t used = 0u;
        fill_sentinel(page);
        memcpy(snap, page, sizeof snap);
        CHECK(woz_hgr_blit_pg_ram(page, NULL, 0u, WOZ_HGR_BIT7_KEEP,
                                  &used) == -WOZ_HGR_EIO);
        CHECK(memcmp(page, snap, sizeof page) == 0);
        CHECK(woz_hgr_blit_pg_ram(page, eof_only, sizeof eof_only,
                                  WOZ_HGR_BIT7_KEEP, &used) == 0);
        CHECK(used == sizeof eof_only);
        CHECK(memcmp(page, snap, sizeof page) == 0);
    }
    printf("PG_FAULT case=malformed_pg cases=%u err=EINVAL/EIO "
           "oob_writes=0 mutated_bytes=0\n",
           (unsigned)(sizeof cases / sizeof cases[0]) + 2u);
    fflush(stdout);
}

static void test_core_pg_worst_case_diff(void)
{
    uint8_t cur[WPU_GFX_HGR_BYTES], prev[WPU_GFX_HGR_BYTES];
    uint8_t dst[WPU_GFX_HGR_BYTES], wire[WPU_GFX_SLOT1_OUT_MAX];
    uint8_t pcur[WPU_GFX_HGR_BYTES], pprev[WPU_GFX_HGR_BYTES];
    size_t need = 0u, used = 0u, i;
    size_t n;
    uint32_t p, y;
    int eof = 0, nops;
    size_t payload = 0u;

    CHECK(WPU_GFX_PG_PAGE_BYTES == 262u);
    CHECK(WPU_GFX_PG_FULL_WIRE_BYTES == (size_t)PG_FULL_WIRE_BYTES);
    build_visible_mask();
    fill_sentinel(cur);
    fill_sentinel(prev);
    /* 8 dirty / 1 clean repeating across both 120-byte visible segments
     * of every 256 B page: PAIRS would expand to 444 B/page / 14,209 B,
     * so each page must fall back to its 262 B full RUN group. */
    for (p = 0u; p < 32u; p++) {
        size_t base = (size_t)p * 256u;
        for (y = 0u; y < 256u; y++) {
            if ((y & 0x7Fu) >= 0x78u)
                continue;
            if (((y & 0x7Fu) % 9u) != 8u)
                cur[base + y] = (uint8_t)(prev[base + y] ^ 0x5Au);
        }
    }
    n = wpu_gfx_diff_hgr_pg(cur, prev, wire, PG_FULL_WIRE_BYTES, &need);
    CHECK(n == PG_FULL_WIRE_BYTES && need == PG_FULL_WIRE_BYTES);
    CHECK(validate_wire(wire, n, &eof, &payload) == 0);
    CHECK(eof == 1 && payload == 7680u);
    fill_sentinel(dst);
    CHECK(wpu_gfx_apply_hgr_pg(dst, wire, n) == 0);
    for (i = 0u; i < WPU_GFX_HGR_BYTES; i++) {
        if (g_visible_mask[i])
            CHECK(dst[i] == cur[i]);
        else
            CHECK(dst[i] == sentinel_byte(i));
    }
    /* An oversized caller buffer must still receive the bounded <= 8,385 B
     * frame, never the old 14,209 B expansion. */
    memset(wire, 0, sizeof wire);
    need = 0u;
    n = wpu_gfx_diff_hgr_pg(cur, prev, wire, sizeof wire, &need);
    CHECK(n == PG_FULL_WIRE_BYTES && need == PG_FULL_WIRE_BYTES);
    /* One byte short -> n=0 with bounded needed, not unbounded expansion. */
    need = 0u;
    n = wpu_gfx_diff_hgr_pg(cur, prev, wire, PG_FULL_WIRE_BYTES - 1u, &need);
    CHECK(n == 0u && need == PG_FULL_WIRE_BYTES);
    /* A single dense short-run page falls back per page: 262 B + EOF. */
    fill_sentinel(pcur);
    fill_sentinel(pprev);
    for (y = 0u; y < 256u; y++) {
        if ((y & 0x7Fu) >= 0x78u)
            continue;
        if (((y & 0x7Fu) % 9u) != 8u)
            pcur[y] = (uint8_t)(pprev[y] ^ 0x5Au);
    }
    need = 0u;
    n = wpu_gfx_diff_hgr_pg(pcur, pprev, wire, sizeof wire, &need);
    CHECK(n == WPU_GFX_PG_PAGE_BYTES + 1u && need == n);
    CHECK(validate_wire(wire, n, &eof, &payload) == 0);
    CHECK(eof == 1 && payload == 240u);
    fill_sentinel(dst);
    nops = woz_hgr_blit_pg_ram(dst, wire, n, WOZ_HGR_BIT7_KEEP, &used);
    CHECK(nops > 0 && used == n);
    for (y = 0u; y < 256u; y++) {
        if ((y & 0x7Fu) >= 0x78u)
            CHECK(dst[y] == sentinel_byte(y));
        else
            CHECK(dst[y] == pcur[y]);
    }
    printf("PG_CORE_API_WORST_CASE pattern=8-dirty-1-clean pages=32 "
           "full_diff_bytes=%u old_pairs_bytes=14209 single_page_bytes=%u "
           "bounded=1\n", (unsigned)PG_FULL_WIRE_BYTES,
           (unsigned)(WPU_GFX_PG_PAGE_BYTES + 1u));
    fflush(stdout);
}

static void test_core_pg_api(void)
{
    uint8_t cur[WPU_GFX_HGR_BYTES], prev[WPU_GFX_HGR_BYTES];
    uint8_t dst[WPU_GFX_HGR_BYTES], wire[WPU_GFX_SLOT1_OUT_MAX];
    size_t need = 0u, i;
    size_t n, n2;
    uint32_t y;

    build_visible_mask();
    fill_sentinel(cur);
    fill_sentinel(prev);
    for (y = 0u; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t off = woz_hgr_row_off[y];
        for (i = 0u; i < WPU_GFX_HGR_ROW_BYTES; i++) {
            cur[off + i] = (uint8_t)((y * 13u + i * 7u + 3u) & 0xFFu);
            prev[off + i] = (uint8_t)(((y * 13u + i * 7u + 3u) ^ 0x55u) & 0xFFu);
        }
    }
    n = wpu_gfx_emit_full_hgr_pg(cur, wire, sizeof wire, &need);
    CHECK(n == PG_FULL_WIRE_BYTES && need == PG_FULL_WIRE_BYTES);
    fill_sentinel(dst);
    CHECK(wpu_gfx_apply_hgr_pg(dst, wire, n) == 0);
    for (y = 0u; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t off = woz_hgr_row_off[y];
        CHECK(memcmp(dst + off, cur + off, WPU_GFX_HGR_ROW_BYTES) == 0);
    }
    for (i = 0u; i < WPU_GFX_HGR_BYTES; i++)
        if (!g_visible_mask[i])
            CHECK(dst[i] == sentinel_byte(i));
    n2 = wpu_gfx_diff_hgr_pg(cur, prev, wire, sizeof wire, &need);
    CHECK(n2 > 0u && need == n2 && n2 < sizeof wire);
    memcpy(dst, prev, sizeof dst);
    CHECK(wpu_gfx_apply_hgr_pg(dst, wire, n2) == 0);
    for (y = 0u; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t off = woz_hgr_row_off[y];
        CHECK(memcmp(dst + off, cur + off, WPU_GFX_HGR_ROW_BYTES) == 0);
    }
    /* Core apply rejects bank/reserved bits, bad op, hole/wrap, no EOF. */
    {
        static const uint8_t bad_bank[] = { 0x40u, 0x00u, 0x80u };
        static const uint8_t bad_rsv[] = { 0x20u, 0x00u, 0x80u };
        static const uint8_t bad_op[] = { 0x00u, 0x19u, 0x00u, 0x80u };
        static const uint8_t bad_hole[] = { 0x00u, 0x01u, 0x78u, 0xAAu, 0x00u, 0x80u };
        static const uint8_t no_eof[] = { 0x00u, 0x00u };
        CHECK(wpu_gfx_apply_hgr_pg(dst, bad_bank, sizeof bad_bank) == -1);
        CHECK(wpu_gfx_apply_hgr_pg(dst, bad_rsv, sizeof bad_rsv) == -1);
        CHECK(wpu_gfx_apply_hgr_pg(dst, bad_op, sizeof bad_op) == -1);
        CHECK(wpu_gfx_apply_hgr_pg(dst, bad_hole, sizeof bad_hole) == -1);
        CHECK(wpu_gfx_apply_hgr_pg(dst, no_eof, sizeof no_eof) == -1);
    }
    /* Consumer bit7 KEEP/SET/CLEAR on a single PG pair op. */
    {
        static const uint8_t one[] = { 0x00u, 0x81u, 0x00u, 0x41u, 0x00u, 0x80u };
        uint8_t page[WPU_GFX_HGR_BYTES];
        size_t used = 0u;
        fill_sentinel(page);
        CHECK(woz_hgr_blit_pg_ram(page, one, sizeof one,
                                  WOZ_HGR_BIT7_SET, &used) == 1);
        CHECK(used == sizeof one && page[0] == 0xC1u);
        CHECK(woz_hgr_blit_pg_ram(page, one, sizeof one,
                                  WOZ_HGR_BIT7_CLEAR, &used) == 1);
        CHECK(page[0] == 0x41u);
        CHECK(woz_hgr_blit_pg_ram(page, one, sizeof one,
                                  WOZ_HGR_BIT7_KEEP, &used) == 1);
        CHECK(page[0] == 0x41u);
    }
    printf("PG_CORE_API full_resync=%u diff_wire=%u apply=bit_exact "
           "malformed_rejected=5 bit7_modes=3\n",
           (unsigned)n, (unsigned)n2);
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

    test_core_pg_api();
    test_core_pg_worst_case_diff();
    run_closed_loop_scene(SK_WIRE_TORUS);
    run_closed_loop_scene(SK_SOLID_TORUS);
    run_closed_loop_scene(SK_SOLID_CUBE);
    run_closed_loop_scene(SK_MAZE);

    test_fault_partial_fifo_drain();
    test_fault_busy_cancel();
    test_fault_foreign_crc32_mid_drain();
    test_fault_owner_teardown();
    test_info_and_wire_mode();
    test_fault_malformed_pg();

    printf("test_wpu_a2pico2_slot1_gfx_pg: %d checks, %d failures\n",
           checks, failures);
    return failures == 0 ? 0 : 1;
}

/* test_wpu_gfx.c -- HOST qualification for portable RP2350 gfx core (A2-4243/A2-4279).
 * ASan+UBSan clean run is the gate; printed tables feed the architecture note.
 * A2-4279 adds: per-destination-page (N-2) HGR shadows + explicit resync,
 * right-edge HGR boundary checks, occlusion/stale-trail proofs, and the
 * 0..6 B gap / whole-row 65C02 span sweep using the A2-4249 a2emu65 fits.
 * A2-4286 adds negative controls for view-at--Z Z ordering/backface culling,
 * HAL BUSY/ERR shadow integrity, and span/geometry boundary rejection.
 * Modeled FPS ceilings use stated budgets only (never claimed as measured HW). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "wpu_gfx_core.h"
#include "wpu_geom_ref.h"

static int fails = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static wpu_gfx_ctx_t ctx;
static uint8_t spans[1u << 18], spans2[1u << 18], dst[WPU_GFX_HGR_BYTES];
static uint8_t hgr_a[WPU_GFX_HGR_BYTES], hgr_b[WPU_GFX_HGR_BYTES];
static uint8_t cap_spans[1u << 18]; static size_t cap_len; static uint32_t cap_seq; static int cap_calls;
static wpu_gfx_submit_status_t mock_status = WPU_GFX_SUBMIT_OK;
static int mock_attempts;
static wpu_gfx_submit_status_t mock_submit(wpu_gfx_hal_t *h, const uint8_t *s, size_t n, uint32_t seq) {
    (void)h; mock_attempts++;
    if (mock_status != WPU_GFX_SUBMIT_OK) return mock_status;
    if (n > sizeof cap_spans) return WPU_GFX_SUBMIT_ERR;
    memcpy(cap_spans, s, n); cap_len = n; cap_seq = seq; cap_calls++; return WPU_GFX_SUBMIT_OK;
}
static wpu_gfx_poll_status_t mock_poll(wpu_gfx_hal_t *h, uint32_t seq) { (void)h; return seq == cap_seq ? WPU_GFX_POLL_DONE : WPU_GFX_POLL_PENDING; }
static void mock_cancel(wpu_gfx_hal_t *h, uint32_t seq) { (void)h; (void)seq; cap_len = 0; }
static void mock_reset(wpu_gfx_submit_status_t st) {
    mock_status = st; mock_attempts = 0; cap_len = 0; cap_seq = 0; cap_calls = 0;
}

static uint64_t fnv(const uint8_t *p, size_t n) { uint64_t h = 1469598103934665603ULL; size_t i; for (i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; } return h; }
static int count_nonzero_fb(void) {
    int count = 0; uint16_t x, y;
    for (y = 0; y < WPU_GFX_H; y++) for (x = 0; x < WPU_GFX_W; x++)
        if (wpu_gfx_peek(&ctx, x, y)) count++;
    return count;
}

/* Viewer at z=-180 (wpu_gfx_project depth = 180+z): smaller depth is nearer
 * and projects larger. Near quad z=-20 => depth 160, larger projected span;
 * far quad z=+20 => depth 200, smaller projected span. Both use outward CCW
 * winding (normal -Z toward viewer at -Z). */
static const int8_t near_v[4][3] = {{-30,-30,-20},{30,-30,-20},{30,30,-20},{-30,30,-20}};
static const int8_t far_v[4][3] = {{-20,-20,20},{20,-20,20},{20,20,20},{-20,20,20}};
static const uint8_t quad_tris[6] = {0,2,1, 0,3,2};
static const uint8_t quad_tris_back[6] = {0,1,2, 0,2,3}; /* normal +Z: culled */

typedef struct { const char *name; size_t total_span_bytes; size_t max_frame; double avg_ratio_hgr; } bench_t;
static void bench_add(bench_t *b, size_t span_bytes) {
    b->total_span_bytes += span_bytes;
    if (span_bytes > b->max_frame) b->max_frame = span_bytes;
}

#define A2_HZ 1023000.0
#define A2_FULL_HGR_COPY_CYCLES 131748u
typedef struct { unsigned long long spans, payload, stream, ram_cycles, fifo_cycles; int eof; } span_stats_t;
static int parse_span_stats(const uint8_t *sp, size_t n, span_stats_t *st) {
    size_t i = 0;
    memset(st, 0, sizeof *st);
    st->stream = (unsigned long long)n;
    while (i < n) {
        size_t k;
        uint32_t row;
        if (i + WPU_GFX_SPAN_HDR > n) return -1;
        row = (uint32_t)sp[i] | ((uint32_t)sp[i+1] << 8);
        k = sp[i + 3];
        if (row == WPU_GFX_SPAN_EOF_ROW) {
            if (sp[i+2] != 0 || k != 0 || i + WPU_GFX_SPAN_HDR != n) return -1;
            st->eof = 1;
            i += WPU_GFX_SPAN_HDR;
            break;
        }
        if (k == 0 || i + WPU_GFX_SPAN_HDR + k > n) return -1;
        st->spans++;
        st->payload += (unsigned long long)k;
        st->ram_cycles += (unsigned long long)(126u + 19u * k);
        st->fifo_cycles += (unsigned long long)(98u + 20u * k);
        i += WPU_GFX_SPAN_HDR + k;
    }
    return i == n ? 0 : -1;
}
static void stats_add(span_stats_t *a, const span_stats_t *b) {
    a->spans += b->spans; a->payload += b->payload;
    a->stream += b->stream; a->ram_cycles += b->ram_cycles;
    a->fifo_cycles += b->fifo_cycles;
}
static uint32_t hgr_scanline_offset_test(uint32_t y) {
    return (y & 7u) * 1024u + ((y >> 3) & 1u) * 128u +
           ((y >> 4) & 3u) * 256u +
           (y >> 6) * WPU_GFX_HGR_ROW_BYTES;
}
#define HGR_FULL_WIRE_BYTES ((size_t)WPU_GFX_HGR_FULL_WIRE_BYTES)
#define HGR_VISIBLE_BYTES ((size_t)WPU_GFX_HGR_SCANLINES * WPU_GFX_HGR_ROW_BYTES)

/* Apply canonical scanline stream and commit deferred shadow state. */
static int apply_scanlines_and_commit(uint8_t page, const uint8_t *spans,
                                      size_t n, uint8_t *screen) {
    if (n == 0) return 0;
    if (wpu_gfx_apply_hgr_scanlines(screen, spans, n) != 0) return -1;
    if (wpu_gfx_commit_pending(&ctx, page, 0) != WPU_GFX_OK) return -2;
    return 0;
}

static const uint8_t *hgr_visible_mask(void) {
    static uint8_t mask[WPU_GFX_HGR_BYTES];
    static int built = 0;
    if (!built) {
        uint32_t y;
        for (y = 0; y < WPU_GFX_HGR_SCANLINES; y++) {
            uint32_t off = wpu_gfx_hgr_byte_offset(0, (uint16_t)y);
            memset(mask + off, 1, WPU_GFX_HGR_ROW_BYTES);
        }
        built = 1;
    }
    return mask;
}
static int hgr_visible_matches(const uint8_t *page, const uint8_t *expect) {
    const uint8_t *mask = hgr_visible_mask();
    size_t i;
    for (i = 0; i < WPU_GFX_HGR_BYTES; i++)
        if (mask[i] && page[i] != expect[i]) return 0;
    return 1;
}
static int hgr_holes_match(const uint8_t *page, uint8_t seed) {
    const uint8_t *mask = hgr_visible_mask();
    size_t i;
    for (i = 0; i < WPU_GFX_HGR_BYTES; i++)
        if (!mask[i] && page[i] != seed) return 0;
    return 1;
}


static void render_scene(int scene, int frame, uint32_t torus, uint32_t cube, uint8_t out[WPU_GFX_HGR_BYTES]) {
    uint8_t ang = (uint8_t)(frame * 8);
    wpu_gfx_clear(&ctx, 0);
    if (scene == 0) wpu_gfx_draw_wireframe(&ctx, 7, torus, ang, (uint8_t)(ang / 2), 0, 15);
    else if (scene == 1) wpu_gfx_draw_solid(&ctx, 7, torus, ang, (uint8_t)(ang / 2), (uint8_t)(ang / 4), 15, 1);
    else if (scene == 2) wpu_gfx_draw_solid(&ctx, 7, cube, ang, (uint8_t)(ang / 2), (uint8_t)(ang / 4), 15, 1);
    else wpu_gfx_render_maze(&ctx, (uint8_t)frame);
    wpu_gfx_encode_hgr(&ctx, out);
}

/* Run 32 rotating frames of a scene; verify dirty-span round-trip bit-for-bit
 * against the independently encoded full HGR image every frame. */
static void run32(const char *name, uint32_t mesh, int solid, bench_t *bench) {
    int f; uint64_t hprev = 0;
    bench->name = name; bench->total_span_bytes = 0; bench->max_frame = 0;
    for (f = 0; f < 32; f++) {
        uint8_t ang = (uint8_t)(f * 8);
        size_t need = 0, n;
        wpu_gfx_clear(&ctx, 0);
        if (solid == 0) wpu_gfx_draw_wireframe(&ctx, 7, mesh, ang, (uint8_t)(ang / 2), 0, 15);
        else if (solid == 1) wpu_gfx_draw_solid(&ctx, 7, mesh, ang, (uint8_t)(ang / 2), (uint8_t)(ang / 4), 15, 1);
        else wpu_gfx_render_maze(&ctx, (uint8_t)f);
        wpu_gfx_encode_hgr(&ctx, hgr_b);
        memset(dst, 0, sizeof dst);
        if (f > 0) memcpy(dst, hgr_a, sizeof dst);
        n = wpu_gfx_diff_spans(hgr_b, f ? hgr_a : dst, WPU_GFX_HGR_BYTES, 40, spans, sizeof spans, &need);
        CHECK(n == need && n > 0, "%s frame %d span size n=%zu need=%zu", name, f, n, need);
        CHECK(wpu_gfx_apply_spans(dst, WPU_GFX_HGR_BYTES, 40, spans, n) == 0, "%s apply", name);
        CHECK(memcmp(dst, hgr_b, WPU_GFX_HGR_BYTES) == 0, "%s frame %d round-trip != full HGR bit-for-bit", name, f);
        bench_add(bench, n);
        memcpy(hgr_a, hgr_b, WPU_GFX_HGR_BYTES);
        { uint64_t h = fnv(hgr_b, WPU_GFX_HGR_BYTES);
          if (f == 1) CHECK(h != hprev, "%s frame1 must differ from frame0 (animation)", name);
          hprev = h; }
        {
            static uint8_t dlo_cur[WPU_GFX_DLORES_BYTES], dlo_dst[WPU_GFX_DLORES_BYTES], dlo_prev2[WPU_GFX_DLORES_BYTES];
            size_t dn; wpu_gfx_encode_dlo(&ctx, dlo_cur);
            dn = wpu_gfx_diff_spans_gap(dlo_cur, dlo_prev2, WPU_GFX_DLORES_BYTES, 80, 2, 0,
                                        spans2, sizeof spans2, NULL);
            if (dn == 0 && memcmp(dlo_cur, dlo_prev2, WPU_GFX_DLORES_BYTES)) CHECK(0, "%s dlo need", name);
            memcpy(dlo_dst, dlo_prev2, sizeof dlo_dst);
            CHECK(wpu_gfx_apply_spans(dlo_dst, WPU_GFX_DLORES_BYTES, 80, spans2, dn) == 0, "%s dlo apply", name);
            CHECK(memcmp(dlo_dst, dlo_cur, WPU_GFX_DLORES_BYTES) == 0, "%s dlo round-trip", name);
            memcpy(dlo_prev2, dlo_cur, sizeof dlo_cur);
        }
    }
    bench->avg_ratio_hgr = (double)bench->total_span_bytes / 32.0 / (double)WPU_GFX_HGR_BYTES;
}

/* Dedicated right-edge HGR boundary and bit-7 palette tests. */
static void test_right_edge(void) {
    static const uint16_t xs[] = {0, 6, 7, 13, 14, 251, 252, 254, 255, 256, 257, 272, 273, 278, 279};
    static const uint16_t ys[] = {0, 1, 8, 191};
    size_t xi, yi;
    uint32_t base191 = wpu_gfx_hgr_byte_offset(0, 191);
    for (yi = 0; yi < sizeof ys / sizeof ys[0]; yi++) {
        uint16_t y = ys[yi];
        uint32_t base = wpu_gfx_hgr_byte_offset(0, y);
        for (xi = 0; xi < sizeof xs / sizeof xs[0]; xi++) {
            uint16_t x = xs[xi];
            uint8_t expect_mask = (uint8_t)(1u << (x % 7));
            uint32_t bo = wpu_gfx_hgr_byte_offset(x, y);
            uint32_t j;
            CHECK(bo == base + (uint32_t)(x / 7), "edge x=%u y=%u bo=%u expected=%u", x, y, bo, base + x / 7);
            CHECK(bo <= 8183u, "edge x=%u y=%u bo=%u > 8183", x, y, bo);
            wpu_gfx_clear(&ctx, 0);
            wpu_gfx_plot(&ctx, (int32_t)x, (int32_t)y, 15);
            wpu_gfx_encode_hgr(&ctx, hgr_a);
            CHECK(hgr_a[bo] == (uint8_t)(expect_mask | 0x80u), "edge x=%u y=%u byte=%02x want=%02x", x, y, hgr_a[bo], expect_mask | 0x80u);
            for (j = 0; j < WPU_GFX_HGR_BYTES; j++)
                if (j != bo && hgr_a[j] != 0) { CHECK(0, "edge x=%u y=%u leaked byte %u=%02x", x, y, j, hgr_a[j]); break; }
            if (x == 255 || x == 256 || x == 279) {
                wpu_gfx_clear(&ctx, 0);
                wpu_gfx_plot(&ctx, (int32_t)x, (int32_t)y, 8); /* on, no palette */
                wpu_gfx_encode_hgr(&ctx, hgr_a);
                CHECK(hgr_a[bo] == expect_mask, "edge x=%u y=%u value8 byte=%02x want=%02x", x, y, hgr_a[bo], expect_mask);
                wpu_gfx_clear(&ctx, 0);
                wpu_gfx_plot(&ctx, (int32_t)x, (int32_t)y, 12); /* palette bit */
                wpu_gfx_encode_hgr(&ctx, hgr_a);
                CHECK(hgr_a[bo] == (uint8_t)(expect_mask | 0x80u), "edge x=%u y=%u value12 byte=%02x", x, y, hgr_a[bo]);
            }
        }
    }
    /* x=255 and x=256 share HGR byte 36 (bits 3 and 4), no carry into byte 37. */
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_plot(&ctx, 255, 0, 8);
    wpu_gfx_plot(&ctx, 256, 0, 12);
    wpu_gfx_encode_hgr(&ctx, hgr_a);
    CHECK(hgr_a[36] == 0x98u, "x=255/256 shared byte=%02x want 0x98", hgr_a[36]);
    CHECK(hgr_a[37] == 0x00u, "x=255/256 byte37=%02x want 0x00", hgr_a[37]);
    /* x=279 is bit 6 of byte 39; bit 7 is palette, never an 8th pixel. */
    CHECK(wpu_gfx_hgr_byte_offset(279, 191) == base191 + 39u && base191 == 8144u,
          "x=279 y=191 offset=%u want 8183", wpu_gfx_hgr_byte_offset(279, 191));
    /* Full right-edge row: all 40 bytes on+palette; no byte 40 overflow. */
    wpu_gfx_clear(&ctx, 0);
    { uint16_t x; for (x = 0; x < WPU_GFX_W; x++) wpu_gfx_plot(&ctx, (int32_t)x, 0, 15); }
    wpu_gfx_encode_hgr(&ctx, hgr_a);
    { uint32_t j; for (j = 0; j < 40; j++) CHECK(hgr_a[j] == 0xFFu, "row0 byte %u=%02x want ff", j, hgr_a[j]);
      CHECK(hgr_a[40] == 0x00u, "row0 overflow byte40=%02x", hgr_a[40]); }
    printf("EDGE x=255,256,279 PASS\n");
}

/* Configurable gap and whole-row encoder unit checks. */
static void test_span_modes(void) {
    static uint8_t p[120], c[120];
    static const size_t want_spans[7] = {6, 5, 4, 3, 3, 3, 3};
    uint8_t g; int whole; size_t n, need;
    wpu_gfx_status_t st;
    memset(p, 0, sizeof p); memset(c, 0, sizeof c);
    c[0] = 1; c[2] = 2; c[5] = 3; c[9] = 4; c[17] = 5; c[40] = 6;
    for (g = 0; g <= WPU_GFX_SPAN_GAP_MAX; g++) {
        span_stats_t ss;
        n = wpu_gfx_diff_spans_gap(c, p, sizeof c, 40, g, 0, spans, sizeof spans, &need);
        CHECK(n == need && n > 0, "gap=%u n=%zu need=%zu", g, n, need);
        CHECK(parse_span_stats(spans, n, &ss) == 0 && ss.spans == want_spans[g],
              "gap=%u spans=%llu want=%zu", g, ss.spans, want_spans[g]);
        memset(dst, 0, sizeof dst);
        CHECK(wpu_gfx_apply_spans(dst, sizeof c, 40, spans, n) == 0 && memcmp(dst, c, sizeof c) == 0,
              "gap=%u round-trip", g);
    }
    n = wpu_gfx_diff_spans_gap(c, p, sizeof c, 40, 0, 1, spans, sizeof spans, &need);
    {
        span_stats_t ss;
        CHECK(parse_span_stats(spans, n, &ss) == 0 && ss.spans == 2 && ss.payload == 80,
              "whole_row spans=%llu payload=%llu want 2/80", ss.spans, ss.payload);
        memset(dst, 0, sizeof dst);
        CHECK(wpu_gfx_apply_spans(dst, sizeof c, 40, spans, n) == 0 && memcmp(dst, c, sizeof c) == 0,
              "whole_row round-trip");
    }
    st = wpu_gfx_set_span_mode(&ctx, WPU_GFX_SPAN_GAP_MAX + 1u, 0);
    CHECK(st == WPU_GFX_ERR_PARAM, "set_span_mode rejects gap>6");
    CHECK(wpu_gfx_set_span_mode(&ctx, 6, 0) == WPU_GFX_OK, "set_span_mode gap6");
    wpu_gfx_get_span_mode(&ctx, &g, &whole);
    CHECK(g == 6 && whole == 0, "get_span_mode gap6 got %u/%d", g, whole);
    CHECK(wpu_gfx_set_span_mode(&ctx, 0, 1) == WPU_GFX_OK, "set_span_mode whole");
    wpu_gfx_get_span_mode(&ctx, &g, &whole);
    CHECK(g == 0 && whole == 1, "get_span_mode whole got %u/%d", g, whole);
    CHECK(wpu_gfx_set_span_mode(&ctx, WPU_GFX_SPAN_MERGE_GAP,
                                (int)WPU_GFX_SPAN_WHOLE_ROW_DEFAULT) == WPU_GFX_OK,
          "restore default span mode");
}

/* Span wire geometry bounds: row_bytes 1..256, row count <=65535. */
static void test_span_bounds(void) {
    static uint8_t a[120], b[120], d[120];
    size_t need, n;
    memset(a, 0, sizeof a); memset(b, 0, sizeof b); b[0] = 1;
    need = 999;
    n = wpu_gfx_diff_spans_gap(a, b, sizeof a, 0, 4, 0, spans, sizeof spans, &need);
    CHECK(n == 0 && need == 0, "row_bytes=0 rejected n=%zu need=%zu", n, need);
    need = 999;
    n = wpu_gfx_diff_spans_gap(a, b, sizeof a, 257, 4, 0, spans, sizeof spans, &need);
    CHECK(n == 0 && need == 0, "row_bytes=257 rejected n=%zu need=%zu", n, need);
    need = 0;
    n = wpu_gfx_diff_spans_gap(a, b, sizeof a, 256, 4, 0, spans, sizeof spans, &need);
    CHECK(n > 0 && n == need, "row_bytes=256 accepted n=%zu need=%zu", n, need);
    memset(d, 0, sizeof d);
    CHECK(wpu_gfx_apply_spans(d, sizeof a, 256, spans, n) == 0 && memcmp(d, a, sizeof a) == 0,
          "row_bytes=256 round-trip");
    need = 999;
    n = wpu_gfx_diff_spans_gap(a, b, 65536u, 1, 4, 0, spans, sizeof spans, &need);
    CHECK(n == 0 && need == 0, "row count >65535 rejected n=%zu need=%zu", n, need);
    CHECK(wpu_gfx_apply_spans(d, sizeof d, 0, spans, 0) == -1, "apply row_bytes=0 rejected");
    CHECK(wpu_gfx_apply_spans(d, sizeof d, 257, spans, 0) == -1, "apply row_bytes=257 rejected");
    CHECK(wpu_gfx_apply_spans(d, 65536u, 1, spans, 0) == -1, "apply row count >65535 rejected");
}

/* Handle generation wraps within 20 bits and never becomes invalid zero. */
static void test_gen_wrap(void) {
    uint32_t h1, h2, h3, slot;
    CHECK(wpu_gfx_builtin_mesh(&ctx, 11, 0, &h1) == WPU_GFX_OK, "gen wrap create");
    slot = WPU_GFX_HANDLE_SLOT(h1);
    ctx.slots[slot].gen = 0xFFFFFu;
    {
        uint32_t h_old = ((uint32_t)WPU_GFX_KIND_MESH << 28) | (0xFFFFFu << 8) | slot;
        CHECK(wpu_gfx_mesh_destroy(&ctx, 11, h_old) == WPU_GFX_OK, "gen wrap destroy");
    }
    CHECK(ctx.slots[slot].gen == 1u, "destroy gen wraps to 1 (got %u)", ctx.slots[slot].gen);
    CHECK(wpu_gfx_builtin_mesh(&ctx, 11, 0, &h2) == WPU_GFX_OK, "gen wrap recreate");
    CHECK(WPU_GFX_HANDLE_GEN(h2) == 1u &&
          wpu_gfx_validate(&ctx, 11, h2, WPU_GFX_KIND_MESH) == WPU_GFX_OK,
          "post-destroy wrap handle gen=%u h=%08x", WPU_GFX_HANDLE_GEN(h2), h2);
    slot = WPU_GFX_HANDLE_SLOT(h2);
    ctx.slots[slot].gen = 0xFFFFFu;
    wpu_gfx_owner_exit(&ctx, 11);
    CHECK(ctx.slots[slot].gen == 1u, "owner_exit gen wraps to 1 (got %u)", ctx.slots[slot].gen);
    CHECK(wpu_gfx_builtin_mesh(&ctx, 11, 0, &h3) == WPU_GFX_OK &&
          WPU_GFX_HANDLE_GEN(h3) == 1u &&
          wpu_gfx_validate(&ctx, 11, h3, WPU_GFX_KIND_MESH) == WPU_GFX_OK,
          "post-owner_exit wrap handle gen=%u h=%08x", WPU_GFX_HANDLE_GEN(h3), h3);
    CHECK(wpu_gfx_mesh_destroy(&ctx, 11, h3) == WPU_GFX_OK, "gen wrap cleanup");
}

/* Both destination pages bit-exact against full HGR redraw over 40
 * alternating Page-1/Page-2 frames (N-2 destination diffing). */
static void run_dual_page_scene(const char *name, int scene, uint32_t torus, uint32_t cube) {
    static uint8_t screen[WPU_GFX_HGR_PAGES][WPU_GFX_HGR_BYTES];
    int f, page;
    memset(screen, 0, sizeof screen);
    wpu_gfx_invalidate_all(&ctx);
    for (f = 0; f < 40; f++) {
        size_t need = 0, n;
        span_stats_t ss;
        page = f & 1;
        render_scene(scene, f, torus, cube, hgr_a);
        n = wpu_gfx_flush_page(&ctx, NULL, (uint8_t)page, spans, sizeof spans, &need);
        CHECK(n == need && n > 0, "%s frame %d n=%zu need=%zu", name, f, n, need);
        CHECK(parse_span_stats(spans, n, &ss) == 0, "%s frame %d parse", name, f);
        if (f < 2) {
            CHECK(ss.spans == 192 && ss.payload == 7680 && n == 8452 && ss.eof == 1,
                  "%s cold Page %d full-resync spans=%llu payload=%llu eof=%d n=%zu",
                  name, page + 1, ss.spans, ss.payload, ss.eof, n);
        }
        CHECK(ss.eof == 1, "%s frame %d missing EOF", name, f);
        CHECK(apply_scanlines_and_commit(page, spans, n, screen[page]) == 0,
              "%s frame %d apply/commit", name, f);
        CHECK(memcmp(screen[page], hgr_a, WPU_GFX_HGR_BYTES) == 0,
              "%s frame %d Page %d bit-exact vs full HGR", name, f, page + 1);
    }
    printf("DUAL_PAGE scene=%s frames=40 page1_bit_exact=1 page2_bit_exact=1\n", name);
}

/* Z-order/projection/culling negative controls (distinct colors, both draw
 * orders, near-larger projection, front/back culling) plus 40 alternating-page
 * far/near frames: uncover (near off) and recover (near on) background pixels. */
static void test_occlusion_dual_page(uint32_t torus, uint32_t cube) {
    uint32_t near_h, far_h, back_h;
    static uint8_t screen[WPU_GFX_HGR_PAGES][WPU_GFX_HGR_BYTES];
    uint8_t near_center, far_center, near_outer, far_outer;
    int f, reveal = 0, recover = 0;
    uint8_t prev_center[2] = {0, 0};
    uint8_t have_prev[2] = {0, 0};
    CHECK(wpu_gfx_mesh_create(&ctx, 7, near_v, 4, NULL, 0, quad_tris, 2, &near_h) == WPU_GFX_OK, "occlusion near mesh");
    CHECK(wpu_gfx_mesh_create(&ctx, 7, far_v, 4, NULL, 0, quad_tris, 2, &far_h) == WPU_GFX_OK, "occlusion far mesh");
    CHECK(wpu_gfx_mesh_create(&ctx, 7, near_v, 4, NULL, 0, quad_tris_back, 2, &back_h) == WPU_GFX_OK, "occlusion back mesh");
    /* distinct colors + projection: near z=-20 (depth 160) is nearer, bigger */
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_solid(&ctx, 7, near_h, 0, 0, 0, 3, 0);
    near_center = wpu_gfx_peek(&ctx, 140, 96);
    near_outer = wpu_gfx_peek(&ctx, 175, 96);
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_solid(&ctx, 7, far_h, 0, 0, 0, 15, 0);
    far_center = wpu_gfx_peek(&ctx, 140, 96);
    far_outer = wpu_gfx_peek(&ctx, 175, 96);
    CHECK(near_center != 0 && far_center != 0 && near_center != far_center,
          "Z distinct colors near=%u far=%u", near_center, far_center);
    CHECK(near_outer == near_center && far_outer == 0,
          "projection near larger span outer near=%u far=%u center near=%u far=%u",
          near_outer, far_outer, near_center, far_center);
    /* far-first and near-first: nearer color must win at center and near outer */
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_solid(&ctx, 7, far_h, 0, 0, 0, 15, 0);
    wpu_gfx_draw_solid(&ctx, 7, near_h, 0, 0, 0, 3, 0);
    CHECK(wpu_gfx_peek(&ctx, 140, 96) == near_center && wpu_gfx_peek(&ctx, 175, 96) == near_outer,
          "far-first Z order center=%u outer=%u want near %u/%u",
          wpu_gfx_peek(&ctx, 140, 96), wpu_gfx_peek(&ctx, 175, 96), near_center, near_outer);
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_solid(&ctx, 7, near_h, 0, 0, 0, 3, 0);
    wpu_gfx_draw_solid(&ctx, 7, far_h, 0, 0, 0, 15, 0);
    CHECK(wpu_gfx_peek(&ctx, 140, 96) == near_center && wpu_gfx_peek(&ctx, 175, 96) == near_outer,
          "near-first Z order center=%u outer=%u want near %u/%u",
          wpu_gfx_peek(&ctx, 140, 96), wpu_gfx_peek(&ctx, 175, 96), near_center, near_outer);
    /* negative control: +Z-facing reversed quad must be culled, front paints */
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_solid(&ctx, 7, back_h, 0, 0, 0, 15, 0);
    CHECK(count_nonzero_fb() == 0, "back-facing quad culled (%d px)", count_nonzero_fb());
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_solid(&ctx, 7, near_h, 0, 0, 0, 3, 0);
    CHECK(count_nonzero_fb() > 0, "front-facing quad paints");
    /* cube front face at identity (outward normal -Z): visible/full bright */
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_solid(&ctx, 7, cube, 0, 0, 0, 15, 0);
    CHECK(wpu_gfx_peek(&ctx, 140, 96) != 0 && count_nonzero_fb() > 0,
          "cube identity front face visible center=%u", wpu_gfx_peek(&ctx, 140, 96));
    /* torus identity still renders solid with corrected outward winding */
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_solid(&ctx, 7, torus, 0, 0, 0, 15, 1);
    CHECK(count_nonzero_fb() > 0, "solid torus identity renders nonzero");
    /* 40-frame alternating pages: far drawn first, near overlays on even toggles */
    memset(screen, 0, sizeof screen);
    wpu_gfx_invalidate_all(&ctx);
    for (f = 0; f < 40; f++) {
        int page = f & 1;
        int near_on = ((f / 2) & 1) != 0;
        uint8_t center;
        size_t need = 0, n;
        wpu_gfx_clear(&ctx, 0);
        wpu_gfx_draw_solid(&ctx, 7, far_h, 0, 0, 0, 15, 0);
        if (near_on) wpu_gfx_draw_solid(&ctx, 7, near_h, 0, 0, 0, 3, 0);
        center = wpu_gfx_peek(&ctx, 140, 96);
        if (!near_on) {
            CHECK(center == far_center && center != near_center,
                  "occlusion far frame %d center=%u far=%u near=%u", f, center, far_center, near_center);
        } else {
            CHECK(center == near_center && center != far_center,
                  "occlusion near frame %d center=%u near=%u far=%u", f, center, near_center, far_center);
        }
        wpu_gfx_encode_hgr(&ctx, hgr_a);
        n = wpu_gfx_flush_page(&ctx, NULL, (uint8_t)page, spans, sizeof spans, &need);
        CHECK(n == need && n > 0, "occlusion frame %d n=%zu need=%zu", f, n, need);
        CHECK(apply_scanlines_and_commit(page, spans, n, screen[page]) == 0, "occlusion apply/commit");
        CHECK(memcmp(screen[page], hgr_a, WPU_GFX_HGR_BYTES) == 0,
              "occlusion frame %d Page %d bit-exact", f, page + 1);
        if (have_prev[page] && prev_center[page] != center) {
            if (near_on) recover++; else reveal++;
        }
        prev_center[page] = center; have_prev[page] = 1;
    }
    CHECK(far_center != 0 && near_center != 0 && far_center != near_center,
          "occlusion colors far=%u near=%u", far_center, near_center);
    CHECK(reveal > 0 && recover > 0, "occlusion transitions reveal=%d recover=%d", reveal, recover);
    CHECK(wpu_gfx_mesh_destroy(&ctx, 7, near_h) == WPU_GFX_OK &&
          wpu_gfx_mesh_destroy(&ctx, 7, far_h) == WPU_GFX_OK &&
          wpu_gfx_mesh_destroy(&ctx, 7, back_h) == WPU_GFX_OK, "occlusion mesh cleanup");
    printf("OCCLUSION frames=40 reveal=%d recover=%d far_pix=%u near_pix=%u bit_exact=1\n",
           reveal, recover, far_center, near_center);
}

/* Fast-moving edge across alternating pages with injected dropped frame,
 * simulated transport drop + invalidate_page, and provider-switch resync. */
static void test_stale_trails_dual_page(void) {
    static const uint16_t bar_x[8] = {10, 255, 256, 279, 120, 50, 230, 200};
    static uint8_t screen[WPU_GFX_HGR_PAGES][WPU_GFX_HGR_BYTES];
    int f, full_resyncs = 0, dropped_done = 0, transport_drop_done = 0, provider_done = 0;
    memset(screen, 0, sizeof screen);
    wpu_gfx_invalidate_all(&ctx);
    for (f = 0; f < 48; f++) {
        int page = f & 1;
        size_t need = 0, n;
        span_stats_t ss;
        int y;
        uint16_t barx = (uint16_t)((bar_x[f & 7] + (f / 8) * 3) % 280);
        wpu_gfx_clear(&ctx, 0);
        for (y = 0; y < (int)WPU_GFX_H; y++) {
            int d;
            for (d = 0; d < 3; d++) {
                int x = (barx + d) % 280;
                wpu_gfx_plot(&ctx, x, y, (uint8_t)(d == 1 ? 12 : 15));
            }
        }
        wpu_gfx_encode_hgr(&ctx, hgr_a);
        if (f == 10) { /* injected dropped frame: no flush/apply at all */
            dropped_done++;
            CHECK(memcmp(screen[page], hgr_a, WPU_GFX_HGR_BYTES) != 0,
                  "dropped frame %d unexpectedly matches old page", f);
            continue;
        }
        if (f == 30) { /* provider switch: both pages externally clobbered */
            provider_done++;
            memset(screen[0], 0xA5, WPU_GFX_HGR_BYTES);
            memset(screen[1], 0x5A, WPU_GFX_HGR_BYTES);
            wpu_gfx_invalidate_all(&ctx);
        }
        n = wpu_gfx_flush_page(&ctx, NULL, (uint8_t)page, spans, sizeof spans, &need);
        CHECK(n == need && n > 0, "stale frame %d n=%zu need=%zu", f, n, need);
        CHECK(parse_span_stats(spans, n, &ss) == 0, "stale frame %d parse", f);
        if (f == 20) { /* transport drop: shadow advances, consumer page does not */
            transport_drop_done++;
            CHECK(wpu_gfx_commit_pending(&ctx, (uint8_t)page, 0) == WPU_GFX_OK,
                  "stale frame %d drop commit", f);
            wpu_gfx_invalidate_page(&ctx, (uint8_t)page);
            continue;
        }
        if (ss.spans == 192 && ss.payload == 7680 && n == 8452 && ss.eof == 1) full_resyncs++;
        CHECK(apply_scanlines_and_commit(page, spans, n, screen[page]) == 0,
              "stale frame %d apply/commit", f);
        CHECK(hgr_visible_matches(screen[page], hgr_a),
              "stale frame %d Page %d trail-free bit-exact", f, page + 1);
        if (f >= 30)
            CHECK(hgr_holes_match(screen[page],
                                  page == 0 ? 0xA5u : 0x5Au),
                  "stale frame %d Page %d screen holes untouched", f, page + 1);
        if (f == 22 || f == 30 || f == 31) {
            CHECK(ss.spans == 192 && ss.payload == 7680 && n == 8452 && ss.eof == 1,
                  "resync frame %d must full-resync spans=%llu payload=%llu n=%zu",
                  f, ss.spans, ss.payload, n);
        }
    }
    CHECK(dropped_done == 1 && transport_drop_done == 1 && provider_done == 1,
          "stale hooks dropped=%d transport=%d provider=%d", dropped_done, transport_drop_done, provider_done);
    CHECK(full_resyncs == 5, "expected 5 full resyncs, got %d", full_resyncs);
    printf("STALE_TRAILS frames=48 dropped=10 transport_drop=20 provider_switch=30 full_resyncs=%d bit_exact=1\n",
           full_resyncs);
}

typedef struct { const char *label; uint8_t gap; int whole; } span_mode_t;
static const span_mode_t sweep_modes[8] = {
    {"gap=0", 0, 0}, {"gap=1", 1, 0}, {"gap=2", 2, 0}, {"gap=3", 3, 0},
    {"gap=4", 4, 0}, {"gap=5", 5, 0}, {"gap=6", 6, 0}, {"whole_row", 0, 1}
};
typedef struct { unsigned long long spans, payload, stream, ram_cycles, fifo_cycles; } sweep_res_t;
static sweep_res_t sweep_res[4][8];

static void run_span_sweep(uint32_t torus, uint32_t cube) {
    static const char *scene_names[4] = {"wireframe-torus32", "solid-torus32", "solid-cube", "maze"};
    static uint8_t frames[32][WPU_GFX_HGR_BYTES];
    int s, m, f;
    const int nframes = 30; /* steady-state alternating-page frames 2..31 */
    for (s = 0; s < 4; s++) {
        for (f = 0; f < 32; f++) render_scene(s, f, torus, cube, frames[f]);
        for (m = 0; m < 8; m++) {
            span_stats_t total;
            memset(&total, 0, sizeof total);
            for (f = 2; f < 32; f++) {
                int changed = memcmp(frames[f], frames[f - 2], WPU_GFX_HGR_BYTES) != 0;
                size_t need = 0;
                size_t n = wpu_gfx_diff_spans_gap(frames[f], frames[f - 2],
                                                  WPU_GFX_HGR_BYTES, 40,
                                                  sweep_modes[m].gap, sweep_modes[m].whole,
                                                  spans, sizeof spans, &need);
                span_stats_t ss;
                CHECK(n == need, "sweep %s %s frame %d n=%zu need=%zu",
                      scene_names[s], sweep_modes[m].label, f, n, need);
                CHECK((n > 0) == changed, "sweep %s %s frame %d changed=%d n=%zu",
                      scene_names[s], sweep_modes[m].label, f, changed, n);
                CHECK(parse_span_stats(spans, n, &ss) == 0, "sweep parse");
                stats_add(&total, &ss);
                if (n) {
                    memcpy(dst, frames[f - 2], WPU_GFX_HGR_BYTES);
                    CHECK(wpu_gfx_apply_spans(dst, WPU_GFX_HGR_BYTES, 40, spans, n) == 0 &&
                          memcmp(dst, frames[f], WPU_GFX_HGR_BYTES) == 0,
                          "sweep %s %s frame %d round-trip", scene_names[s], sweep_modes[m].label, f);
                }
            }
            sweep_res[s][m].spans = total.spans;
            sweep_res[s][m].payload = total.payload;
            sweep_res[s][m].stream = total.stream;
            sweep_res[s][m].ram_cycles = total.ram_cycles;
            sweep_res[s][m].fifo_cycles = total.fifo_cycles;
            printf("SWEEP scene=%s mode=%s frames=%d spans_total=%llu spans_per_frame=%.3f "
                   "payload_total=%llu payload_per_frame=%.3f stream_per_frame=%.3f "
                   "ram_cycles_total=%llu ram_cycles_per_frame=%.2f "
                   "fifo_cycles_total=%llu fifo_cycles_per_frame=%.2f "
                   "ram_fps=%.2f fifo_fps=%.2f\n",
                   scene_names[s], sweep_modes[m].label, nframes,
                   total.spans, (double)total.spans / nframes,
                   total.payload, (double)total.payload / nframes, (double)total.stream / nframes,
                   total.ram_cycles, (double)total.ram_cycles / nframes,
                   total.fifo_cycles, (double)total.fifo_cycles / nframes,
                   A2_HZ / ((double)total.ram_cycles / nframes),
                   A2_HZ / ((double)total.fifo_cycles / nframes));
        }
    }
    printf("FULL_COPY cycles=%u fps=%.2f span_bytes=%u\n",
           A2_FULL_HGR_COPY_CYCLES, A2_HZ / (double)A2_FULL_HGR_COPY_CYCLES,
           WPU_GFX_HGR_BYTES);
    for (m = 0; m < 8; m++) {
        unsigned long long ram = 0, fifo = 0, sp = 0, pay = 0;
        for (s = 0; s < 4; s++) {
            ram += sweep_res[s][m].ram_cycles;
            fifo += sweep_res[s][m].fifo_cycles;
            sp += sweep_res[s][m].spans;
            pay += sweep_res[s][m].payload;
        }
        printf("SWEEP_TOTAL mode=%s scenes=4 frames_per_scene=%d total_spans=%llu "
               "total_payload=%llu total_ram_cycles=%llu total_fifo_cycles=%llu "
               "mean_ram_cycles_per_frame=%.2f mean_fifo_cycles_per_frame=%.2f "
               "mean_ram_fps=%.2f mean_fifo_fps=%.2f\n",
               sweep_modes[m].label, nframes, sp, pay, ram, fifo,
               (double)ram / (4.0 * nframes), (double)fifo / (4.0 * nframes),
               A2_HZ / ((double)ram / (4.0 * nframes)),
               A2_HZ / ((double)fifo / (4.0 * nframes)));
    }
    {
        int best_comb = 0, best_fifo = 0, best_ram = 0;
        unsigned long long bc = ~0ULL, bf = ~0ULL, br = ~0ULL;
        for (m = 0; m < 8; m++) {
            unsigned long long cr = 0, cf = 0;
            for (s = 0; s < 4; s++) {
                cr += sweep_res[s][m].ram_cycles;
                cf += sweep_res[s][m].fifo_cycles;
            }
            if (cf < bf) { bf = cf; best_fifo = m; }
            if (cr < br) { br = cr; best_ram = m; }
            if (cr + cf < bc) { bc = cr + cf; best_comb = m; }
        }
        printf("SWEEP_BEST metric=fifo mode=%s cycles=%llu\n", sweep_modes[best_fifo].label, bf);
        printf("SWEEP_BEST metric=ram mode=%s cycles=%llu\n", sweep_modes[best_ram].label, br);
        printf("SWEEP_BEST metric=combined mode=%s cycles=%llu\n", sweep_modes[best_comb].label, bc);
    }
    {
        uint8_t gap = 0; int whole = 0;
        wpu_gfx_get_span_mode(&ctx, &gap, &whole);
        printf("SPAN_DEFAULT gap=%u whole_row=%d\n", (unsigned)gap, whole);
        CHECK(gap == WPU_GFX_SPAN_MERGE_GAP && whole == (int)WPU_GFX_SPAN_WHOLE_ROW_DEFAULT,
              "default span mode %u/%d != macros %u/%u", gap, whole,
              WPU_GFX_SPAN_MERGE_GAP, WPU_GFX_SPAN_WHOLE_ROW_DEFAULT);
    }
}

static void test_hal_submit_integrity(uint32_t torus) {
    wpu_gfx_hal_t hal;
    static uint8_t saved_shadow[WPU_GFX_HGR_BYTES];
    static uint8_t dst_hgr[WPU_GFX_HGR_BYTES];
    size_t n, need;
    uint32_t seq0, frames0;
    uint8_t page0, page_before;
    memset(&hal, 0, sizeof hal); hal.board = WPU_GFX_BOARD_HOST_NULL;
    hal.caps = WPU_GFX_HAL_CAP_ASYNC_SUBMIT | WPU_GFX_HAL_CAP_POLL | WPU_GFX_HAL_CAP_BURST_FIFO;
    hal.max_burst_bytes = 4096; hal.submit = mock_submit; hal.poll = mock_poll; hal.cancel = mock_cancel;
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_draw_wireframe(&ctx, 7, torus, 24, 8, 0, 15);
    wpu_gfx_invalidate_all(&ctx);
    page0 = ctx.hgr_dst_page;
    seq0 = ctx.seq; frames0 = ctx.frames;
    memcpy(saved_shadow, ctx.hgr_shadow[page0], WPU_GFX_HGR_BYTES);
    /* cold/invalid page: BUSY and ERR preserve shadow/valid/page/seq/frames */
    mock_reset(WPU_GFX_SUBMIT_BUSY);
    n = wpu_gfx_flush(&ctx, &hal, spans, sizeof spans, &need);
    CHECK(n == 0 && need == HGR_FULL_WIRE_BYTES, "HAL BUSY cold n=%zu need=%zu", n, need);
    CHECK(mock_attempts == 1 && cap_calls == 0 &&
          !wpu_gfx_has_pending(&ctx), "HAL BUSY cold attempts=%d ok=%d", mock_attempts, cap_calls);
    CHECK(ctx.hgr_shadow_valid[page0] == 0 && ctx.hgr_dst_page == page0 &&
          ctx.seq == seq0 && ctx.frames == frames0 &&
          memcmp(ctx.hgr_shadow[page0], saved_shadow, WPU_GFX_HGR_BYTES) == 0,
          "HAL BUSY cold preserves shadow/valid/page/seq/frames");
    mock_reset(WPU_GFX_SUBMIT_ERR);
    n = wpu_gfx_flush(&ctx, &hal, spans, sizeof spans, &need);
    CHECK(n == 0 && need == HGR_FULL_WIRE_BYTES, "HAL ERR cold n=%zu need=%zu", n, need);
    CHECK(mock_attempts == 1 && cap_calls == 0 &&
          !wpu_gfx_has_pending(&ctx) &&
          ctx.hgr_shadow_valid[page0] == 0 && ctx.hgr_dst_page == page0 &&
          ctx.seq == seq0 && ctx.frames == frames0 &&
          memcmp(ctx.hgr_shadow[page0], saved_shadow, WPU_GFX_HGR_BYTES) == 0,
          "HAL ERR cold preserves shadow/valid/page/seq/frames");
    /* retry OK emits full canonical resync and stages deferred pending */
    mock_reset(WPU_GFX_SUBMIT_OK);
    n = wpu_gfx_flush(&ctx, &hal, spans, sizeof spans, &need);
    CHECK(n == need && n == HGR_FULL_WIRE_BYTES, "HAL cold retry n=%zu need=%zu", n, need);
    CHECK(mock_attempts == 1 && cap_calls == 1 && cap_len == n &&
          memcmp(cap_spans, spans, n) == 0 &&
          wpu_gfx_has_pending(&ctx) && ctx.pending_page == page0 &&
          ctx.pending_seq == cap_seq && ctx.seq == seq0 + 1u &&
          ctx.frames == frames0 && ctx.hgr_shadow_valid[page0] == 0 &&
          memcmp(ctx.hgr_shadow[page0], saved_shadow, WPU_GFX_HGR_BYTES) == 0 &&
          ctx.hgr_dst_page == (uint8_t)(page0 ^ 1u),
          "HAL cold retry stages pending without committing shadow");
    CHECK(wpu_gfx_commit_pending(&ctx, page0, cap_seq) == WPU_GFX_OK &&
          !wpu_gfx_has_pending(&ctx) && ctx.hgr_shadow_valid[page0] == 1 &&
          memcmp(ctx.hgr_shadow[page0], ctx.hgr_cur, WPU_GFX_HGR_BYTES) == 0 &&
          ctx.seq == seq0 + 1u && ctx.frames == frames0 + 1u,
          "HAL cold retry commit updates shadow/valid/frames");
    /* valid-page diff: BUSY/ERR preserve old shadow; retry diffs cleanly */
    memcpy(saved_shadow, ctx.hgr_shadow[page0], WPU_GFX_HGR_BYTES);
    seq0 = ctx.seq; frames0 = ctx.frames;
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_draw_wireframe(&ctx, 7, torus, 16, 8, 0, 15);
    mock_reset(WPU_GFX_SUBMIT_BUSY);
    n = wpu_gfx_flush_page(&ctx, &hal, page0, spans, sizeof spans, &need);
    CHECK(n == 0 && need > 0, "HAL BUSY valid diff n=%zu need=%zu", n, need);
    CHECK(mock_attempts == 1 && cap_calls == 0 && !wpu_gfx_has_pending(&ctx) &&
          ctx.hgr_shadow_valid[page0] == 1 &&
          memcmp(ctx.hgr_shadow[page0], saved_shadow, WPU_GFX_HGR_BYTES) == 0 &&
          ctx.hgr_dst_page == (uint8_t)(page0 ^ 1u) &&
          ctx.seq == seq0 && ctx.frames == frames0,
          "HAL BUSY valid diff preserves shadow/page/seq/frames");
    mock_reset(WPU_GFX_SUBMIT_ERR);
    {
        size_t need2 = 0;
        n = wpu_gfx_flush_page(&ctx, &hal, page0, spans, sizeof spans, &need2);
        CHECK(n == 0 && need2 > 0 && mock_attempts == 1 && cap_calls == 0 &&
              !wpu_gfx_has_pending(&ctx) &&
              ctx.hgr_shadow_valid[page0] == 1 &&
              memcmp(ctx.hgr_shadow[page0], saved_shadow, WPU_GFX_HGR_BYTES) == 0 &&
              ctx.hgr_dst_page == (uint8_t)(page0 ^ 1u) &&
              ctx.seq == seq0 && ctx.frames == frames0,
              "HAL ERR valid diff preserves shadow/page/seq/frames");
        need = need2;
    }
    mock_reset(WPU_GFX_SUBMIT_OK);
    n = wpu_gfx_flush_page(&ctx, &hal, page0, spans, sizeof spans, &need);
    CHECK(n > 0 && n == need, "HAL retry diff n=%zu need=%zu", n, need);
    CHECK(mock_attempts == 1 && cap_calls == 1 && cap_len == n &&
          memcmp(cap_spans, spans, n) == 0 &&
          wpu_gfx_has_pending(&ctx) && ctx.pending_page == page0 &&
          ctx.hgr_shadow_valid[page0] == 1 &&
          memcmp(ctx.hgr_shadow[page0], saved_shadow, WPU_GFX_HGR_BYTES) == 0 &&
          ctx.frames == frames0,
          "HAL retry diff stages pending; old shadow untouched");
    memcpy(dst_hgr, saved_shadow, WPU_GFX_HGR_BYTES);
    CHECK(wpu_gfx_apply_hgr_scanlines(dst_hgr, spans, n) == 0 &&
          hgr_visible_matches(dst_hgr, ctx.hgr_cur),
          "HAL retry diff applies cleanly");
    CHECK(wpu_gfx_commit_pending(&ctx, page0, 0) == WPU_GFX_OK &&
          !wpu_gfx_has_pending(&ctx) &&
          ctx.hgr_shadow_valid[page0] == 1 &&
          memcmp(ctx.hgr_shadow[page0], ctx.hgr_cur, WPU_GFX_HGR_BYTES) == 0 &&
          ctx.seq == seq0 + 1u && ctx.frames == frames0 + 1u,
          "HAL retry diff commit updates shadow/seq/frames");
    /* A2-4305 fail-closed rule: a new flush while a prior batch is
     * uncommitted invalidates the prior pending page shadow before flushing. */
    seq0 = ctx.seq; frames0 = ctx.frames;
    memcpy(saved_shadow, ctx.hgr_shadow[page0], WPU_GFX_HGR_BYTES);
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_draw_wireframe(&ctx, 7, torus, 44, 8, 0, 15);
    mock_reset(WPU_GFX_SUBMIT_OK);
    n = wpu_gfx_flush_page(&ctx, &hal, page0, spans, sizeof spans, &need);
    CHECK(n > 0 && n < HGR_FULL_WIRE_BYTES && wpu_gfx_has_pending(&ctx) &&
          ctx.pending_page == page0 && ctx.hgr_shadow_valid[page0] == 1,
          "HAL pending batch before supersede n=%zu", n);
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_draw_wireframe(&ctx, 7, torus, 52, 8, 0, 15);
    n = wpu_gfx_flush_page(&ctx, &hal, page0, spans, sizeof spans, &need);
    CHECK(n == need && n == HGR_FULL_WIRE_BYTES && cap_len == n &&
          wpu_gfx_has_pending(&ctx) && ctx.pending_page == page0 &&
          ctx.hgr_shadow_valid[page0] == 0 &&
          ctx.seq == seq0 + 2u && ctx.frames == frames0,
          "HAL superseding flush invalidates prior pending page (full resync)");
    CHECK(wpu_gfx_commit_pending(&ctx, page0, 0) == WPU_GFX_OK &&
          ctx.hgr_shadow_valid[page0] == 1 &&
          memcmp(ctx.hgr_shadow[page0], ctx.hgr_cur, WPU_GFX_HGR_BYTES) == 0 &&
          ctx.frames == frames0 + 1u,
          "HAL superseding flush commit updates only new batch");
    /* wpu_gfx_flush(needed=NULL) overflow must not flip page or submit */
    page_before = ctx.hgr_dst_page;
    seq0 = ctx.seq; frames0 = ctx.frames;
    {
        uint8_t target = (uint8_t)(page_before & 1u);
        memcpy(saved_shadow, ctx.hgr_shadow[target], WPU_GFX_HGR_BYTES);
        wpu_gfx_clear(&ctx, 0);
        wpu_gfx_draw_wireframe(&ctx, 7, torus, 40, 8, 0, 15);
        mock_reset(WPU_GFX_SUBMIT_OK);
        n = wpu_gfx_flush(&ctx, &hal, spans, 8, NULL);
        CHECK(n == 0, "HAL needed=NULL tiny cap n=%zu", n);
        CHECK(mock_attempts == 0 && ctx.hgr_dst_page == page_before &&
              ctx.seq == seq0 && ctx.frames == frames0 &&
              !wpu_gfx_has_pending(&ctx) &&
              memcmp(ctx.hgr_shadow[target], saved_shadow, WPU_GFX_HGR_BYTES) == 0,
              "HAL needed=NULL tiny cap preserves shadow/page/seq/frames/no-submit");
        n = wpu_gfx_flush(&ctx, &hal, spans, sizeof spans, &need);
        CHECK(n > 0 && n == need && ctx.hgr_dst_page == (uint8_t)(page_before ^ 1u) &&
              ctx.seq == seq0 + 1u && ctx.frames == frames0 &&
              wpu_gfx_has_pending(&ctx),
              "HAL tiny-cap retry stages/flips n=%zu need=%zu", n, need);
        CHECK(wpu_gfx_commit_pending(&ctx, target, 0) == WPU_GFX_OK &&
              ctx.frames == frames0 + 1u,
              "HAL tiny-cap retry commit frames");
    }
}

/* A2-4305 canonical scanline geometry, EOF sentinel, deferred commit,
 * commit error codes, and unchanged-frame page-alternation behavior. */
static void test_canonical_scanlines_and_commit(void) {
    static uint8_t cur[WPU_GFX_HGR_BYTES], page[WPU_GFX_HGR_BYTES];
    size_t n, need;
    span_stats_t ss;
    uint32_t y;
    const uint8_t *vis = hgr_visible_mask();

    wpu_gfx_init(&ctx);
    wpu_gfx_clear(&ctx, 0);
    for (y = 0; y < WPU_GFX_H; y++) {
        wpu_gfx_plot(&ctx, 0, (int32_t)y, 12);
        wpu_gfx_plot(&ctx, 6, (int32_t)y, 12);
        wpu_gfx_plot(&ctx, 7, (int32_t)y, 8);
        wpu_gfx_plot(&ctx, 255, (int32_t)y, 8);
        wpu_gfx_plot(&ctx, 256, (int32_t)y, 12);
        wpu_gfx_plot(&ctx, 279, (int32_t)y, 12);
    }
    wpu_gfx_encode_hgr(&ctx, cur);

    n = wpu_gfx_diff_hgr_scanlines(cur, NULL, 4u, 0, spans, sizeof spans, &need);
    CHECK(n == need && n == HGR_FULL_WIRE_BYTES, "canonical full n=%zu need=%zu", n, need);
    CHECK(parse_span_stats(spans, n, &ss) == 0 &&
          ss.spans == 192 && ss.payload == 7680 && ss.eof == 1,
          "canonical full stats spans=%llu payload=%llu eof=%d",
          ss.spans, ss.payload, ss.eof);
    memset(page, 0xA5, sizeof page);
    CHECK(wpu_gfx_apply_hgr_scanlines(page, spans, n) == 0 &&
          hgr_visible_matches(page, cur) && hgr_holes_match(page, 0xA5u),
          "canonical full apply visible bit-exact + holes untouched");
    CHECK(page[0] == cur[0] &&
          (page[hgr_scanline_offset_test(0) + 36u] & 0x08u) != 0 &&
          (page[hgr_scanline_offset_test(0) + 36u] & 0x10u) != 0 &&
          (page[hgr_scanline_offset_test(0) + 39u] & 0x40u) != 0,
          "canonical marker x=0/255/256/279 bytes");
    (void)vis;

    /* Diff path: one changed pixel yields spans + EOF and applies exact. */
    wpu_gfx_plot(&ctx, 256, 140, 0);
    wpu_gfx_encode_hgr(&ctx, cur);
    n = wpu_gfx_diff_hgr_scanlines(cur, page, 4u, 0, spans, sizeof spans, &need);
    CHECK(n == need && n > 4 && n < HGR_FULL_WIRE_BYTES &&
          parse_span_stats(spans, n, &ss) == 0 && ss.eof == 1,
          "canonical diff n=%zu need=%zu eof=%d", n, need, ss.eof);
    CHECK(wpu_gfx_apply_hgr_scanlines(page, spans, n) == 0 &&
          hgr_visible_matches(page, cur) && hgr_holes_match(page, 0xA5u),
          "canonical diff apply bit-exact");

    /* Malformed canonical records fail closed; legacy EOF-free passes. */
    {
        static const uint8_t bad_row192[5] = { 192u, 0u, 0u, 1u, 0x55u };
        static const uint8_t bad_len0[4] = { 191u, 0u, 39u, 0u };
        static const uint8_t bad_len255[4] = { 191u, 0u, 39u, 255u };
        static const uint8_t bad_eof_len[5] = { 0xFFu, 0xFFu, 0u, 1u, 0x55u };
        static const uint8_t bad_eof_extra[5] = { 0xFFu, 0xFFu, 0u, 0u, 0u };
        static const uint8_t legacy[5] = { 0u, 0u, 0u, 1u, 0x55u };
        uint8_t dst[WPU_GFX_HGR_BYTES];
        memset(dst, 0xA5, sizeof dst);
        CHECK(wpu_gfx_apply_hgr_scanlines(dst, bad_row192, sizeof bad_row192) == -1,
              "canonical apply rejects row 192");
        CHECK(wpu_gfx_apply_hgr_scanlines(dst, bad_len0, sizeof bad_len0) == -1,
              "canonical apply rejects len=0");
        CHECK(wpu_gfx_apply_hgr_scanlines(dst, bad_len255, sizeof bad_len255) == -1,
              "canonical apply rejects off+len>40");
        CHECK(wpu_gfx_apply_hgr_scanlines(dst, bad_eof_len, sizeof bad_eof_len) == -1,
              "canonical apply rejects malformed EOF");
        CHECK(wpu_gfx_apply_hgr_scanlines(dst, bad_eof_extra, sizeof bad_eof_extra) == -1,
              "canonical apply rejects bytes after EOF");
        CHECK(wpu_gfx_apply_hgr_scanlines(dst, legacy, sizeof legacy) == 0 &&
              dst[0] == 0x55u, "canonical apply accepts legacy EOF-free");
        CHECK(hgr_holes_match(dst, 0xA5u), "canonical apply never touches holes");
    }

    /* Deferred commit API errors and explicit seq matching. */
    wpu_gfx_init(&ctx);
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_draw_wireframe(&ctx, 7, 0u, 12, 8, 0, 15); /* invalid handle no-op */
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_plot(&ctx, 10, 10, 15);
    wpu_gfx_invalidate_all(&ctx);
    CHECK(wpu_gfx_commit_pending(&ctx, 0, 0) == WPU_GFX_ERR_STALE,
          "commit without pending is stale");
    n = wpu_gfx_flush_page(&ctx, NULL, 0u, spans, sizeof spans, &need);
    CHECK(n == HGR_FULL_WIRE_BYTES && wpu_gfx_has_pending(&ctx) &&
          ctx.pending_page == 0u && ctx.pending_seq == ctx.seq &&
          ctx.hgr_shadow_valid[0] == 0u,
          "flush stages pending only (shadow untouched)");
    {
        uint32_t pseq = ctx.pending_seq;
        CHECK(wpu_gfx_commit_pending(&ctx, 1u, 0) == WPU_GFX_ERR_STALE,
              "commit wrong page stale");
        CHECK(wpu_gfx_commit_pending(&ctx, 0u, pseq + 1u) == WPU_GFX_ERR_STALE,
              "commit wrong seq stale");
        CHECK(wpu_gfx_has_pending(&ctx), "failed commit keeps pending");
        CHECK(wpu_gfx_commit_pending(&ctx, 0u, pseq) == WPU_GFX_OK,
              "commit explicit seq ok");
        CHECK(!wpu_gfx_has_pending(&ctx) && ctx.hgr_shadow_valid[0] == 1u,
              "commit clears pending/sets valid");
    }

    /* wpu_gfx_flush unchanged frame must not flip hgr_dst_page. */
    wpu_gfx_init(&ctx);
    wpu_gfx_invalidate_all(&ctx);
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_plot(&ctx, 20, 20, 15);
    n = wpu_gfx_flush(&ctx, NULL, spans, sizeof spans, &need);
    CHECK(n == HGR_FULL_WIRE_BYTES && ctx.hgr_dst_page == 1u &&
          wpu_gfx_commit_pending(&ctx, 0u, 0) == WPU_GFX_OK,
          "flush page0 stages/flips/commits");
    n = wpu_gfx_flush(&ctx, NULL, spans, sizeof spans, &need);
    CHECK(n == HGR_FULL_WIRE_BYTES && ctx.hgr_dst_page == 0u &&
          wpu_gfx_commit_pending(&ctx, 1u, 0) == WPU_GFX_OK,
          "flush page1 stages/flips/commits");
    n = wpu_gfx_flush(&ctx, NULL, spans, sizeof spans, &need);
    CHECK(n == 0u && need == 0u && ctx.hgr_dst_page == 0u &&
          !wpu_gfx_has_pending(&ctx),
          "unchanged flush does not flip hgr_dst_page (got dst=%u n=%zu need=%zu)",
          ctx.hgr_dst_page, n, need);
    /* Abort pending helper clears pending and invalidates page. */
    wpu_gfx_clear(&ctx, 0);
    wpu_gfx_plot(&ctx, 21, 20, 15);
    n = wpu_gfx_flush_page(&ctx, NULL, 0u, spans, sizeof spans, &need);
    CHECK(n > 0 && wpu_gfx_has_pending(&ctx) && ctx.hgr_shadow_valid[0] == 1u,
          "pre-abort pending staged");
    wpu_gfx_abort_pending(&ctx);
    CHECK(!wpu_gfx_has_pending(&ctx) && ctx.hgr_shadow_valid[0] == 0u,
          "abort pending clears pending + invalidates page");
}

int main(void) {
    uint32_t cube, torus, tex_h; wpu_gfx_v3_t rot[64]; wpu_gfx_pv_t pv[64];
    bench_t b_wire = {0}, b_solid = {0}, b_cube = {0}, b_maze = {0};
    /* ctx bytes budget */
    printf("CTX_BYTES %zu (RP2350 SRAM 532480)\n", wpu_gfx_ctx_bytes());
    CHECK(wpu_gfx_ctx_bytes() <= 240000u, "ctx exceeds 240000 B compact target: %zu", wpu_gfx_ctx_bytes());
    wpu_gfx_init(&ctx);
    { uint8_t g = 0; int w = 0; wpu_gfx_get_span_mode(&ctx, &g, &w);
      CHECK(g == WPU_GFX_SPAN_MERGE_GAP && w == (int)WPU_GFX_SPAN_WHOLE_ROW_DEFAULT,
            "init span mode %u/%d", g, w); }
    /* handle lifecycle */
    CHECK(wpu_gfx_builtin_mesh(&ctx, 7, 0, &cube) == WPU_GFX_OK, "cube create");
    CHECK(wpu_gfx_builtin_mesh(&ctx, 7, 2, &torus) == WPU_GFX_OK, "torus create");
    CHECK(wpu_gfx_validate(&ctx, 7, cube, WPU_GFX_KIND_MESH) == WPU_GFX_OK, "validate cube");
    CHECK(wpu_gfx_validate(&ctx, 8, cube, WPU_GFX_KIND_MESH) == WPU_GFX_ERR_OWNER, "wrong owner rejected");
    /* sin256 parity: identity rotation of (40,0,0) -> rot (40,0,0), proj x=196,y=96 */
    wpu_gfx_transform(wpu_geom_torus32_v, 32, 0, 0, 0, rot);
    CHECK(rot[0].x > 35 && rot[0].x <= 40 && rot[0].y == 0 && rot[0].z == 0, "identity transform v0 (%d,%d,%d) (sin256[64]=127, not 128)", rot[0].x, rot[0].y, rot[0].z);
    wpu_gfx_project(rot, 32, pv);
    CHECK(pv[0].sy == 96 && pv[0].sx > 185 && pv[0].sx < 200, "project v0 (%d,%d)", pv[0].sx, pv[0].sy);
    /* transform parity vs geom_ref rotation arithmetic at angles 16,32,48 */
    {
        static const int8_t tv[1][3] = {{20, 10, -5}}; wpu_gfx_v3_t r1[1];
        int cx = wpu_geom_sin256[(16+64)&255], sx = wpu_geom_sin256[16];
        int cy = wpu_geom_sin256[(32+64)&255], sy = wpu_geom_sin256[32];
        int cz = wpu_geom_sin256[(48+64)&255], sz = wpu_geom_sin256[48];
        int yy = (10*cx - (-5)*sx)>>7, zz = (10*sx + (-5)*cx)>>7;
        int xx = (20*cy + zz*sy)>>7, z2 = (-20*sy + zz*cy)>>7;
        int ex = (xx*cz - yy*sz)>>7, ey = (xx*sz + yy*cz)>>7;
        wpu_gfx_transform(tv, 1, 16, 32, 48, r1);
        CHECK(r1[0].x == ex && r1[0].y == ey && r1[0].z == z2, "sin256 parity rot (%d,%d,%d) want (%d,%d,%d)", r1[0].x, r1[0].y, r1[0].z, ex, ey, z2);
    }
    /* wireframe determinism */
    wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_wireframe(&ctx, 7, torus, 16, 8, 0, 15);
    { static uint8_t snap[WPU_GFX_FB_BYTES]; int nz1 = count_nonzero_fb();
      memcpy(snap, ctx.fb[ctx.cur], WPU_GFX_FB_BYTES);
      wpu_gfx_clear(&ctx, 0); wpu_gfx_draw_wireframe(&ctx, 7, torus, 16, 8, 0, 15);
      CHECK(memcmp(snap, ctx.fb[ctx.cur], WPU_GFX_FB_BYTES) == 0, "wireframe determinism");
      CHECK(nz1 > 200, "torus wireframe pixels %d", nz1); }
    /* stale rejection after destroy + owner cleanup */
    CHECK(wpu_gfx_mesh_destroy(&ctx, 7, cube) == WPU_GFX_OK, "destroy cube");
    CHECK(wpu_gfx_validate(&ctx, 7, cube, WPU_GFX_KIND_MESH) == WPU_GFX_ERR_STALE, "stale after destroy");
    CHECK(wpu_gfx_builtin_mesh(&ctx, 7, 0, &cube) == WPU_GFX_OK && cube != 0, "recreate cube");
    { static const uint8_t tx[4] = {1,2,3,4};
      CHECK(wpu_gfx_texture_create(&ctx, 9, tx, 2, 2, &tex_h) == WPU_GFX_OK, "tex create");
      wpu_gfx_owner_exit(&ctx, 9);
      CHECK(wpu_gfx_validate(&ctx, 9, tex_h, WPU_GFX_KIND_TEXTURE) == WPU_GFX_ERR_STALE, "owner_exit invalidates"); }
    test_gen_wrap();
    /* HGR offsets (dhgrtest.s row_addr interleave) */
    CHECK(wpu_gfx_hgr_byte_offset(0,0) == 0, "hgr 0");
    CHECK(wpu_gfx_hgr_byte_offset(0,1) == 1024, "hgr row1 %u", wpu_gfx_hgr_byte_offset(0,1));
    CHECK(wpu_gfx_hgr_byte_offset(0,8) == 128, "hgr row8 %u", wpu_gfx_hgr_byte_offset(0,8));
    CHECK(wpu_gfx_hgr_byte_offset(0,16) == 256, "hgr row16 %u", wpu_gfx_hgr_byte_offset(0,16));
    CHECK(wpu_gfx_hgr_byte_offset(0,64) == 40, "hgr row64 %u", wpu_gfx_hgr_byte_offset(0,64));
    CHECK(wpu_gfx_hgr_byte_offset(279,191) == 8183, "hgr last %u", wpu_gfx_hgr_byte_offset(279,191));
    /* HGR on/off round-trip: decode(encode) vs thresholded source */
    wpu_gfx_clear(&ctx, 0);
    { int x, y, bad = 0;
      for (y = 0; y < 192; y++) for (x = 0; x < 280; x += 7)
          wpu_gfx_plot(&ctx, x, y, (uint8_t)(((x/7 + y) & 1) ? 15 : 0));
      wpu_gfx_encode_hgr(&ctx, hgr_a);
      for (y = 0; y < 192; y++) for (x = 0; x < 280; x++) {
          uint32_t bo = wpu_gfx_hgr_byte_offset((uint16_t)x,(uint16_t)y);
          int on = (hgr_a[bo] >> (x%7)) & 1;
          int want = wpu_gfx_peek(&ctx, (uint16_t)x, (uint16_t)y) >= 8;
          if (on != want) bad++;
      }
      CHECK(bad == 0, "HGR 7-bit round-trip mismatches %d", bad);
      wpu_gfx_clear(&ctx, 0); wpu_gfx_plot(&ctx, 0, 0, 12);
      wpu_gfx_encode_hgr(&ctx, hgr_a);
      CHECK((hgr_a[wpu_gfx_hgr_byte_offset(0,0)] & 0x80) != 0,
            "palette bit set for index >=12");
      wpu_gfx_clear(&ctx, 0); wpu_gfx_plot(&ctx, 0, 0, 8);
      wpu_gfx_encode_hgr(&ctx, hgr_a);
      CHECK((hgr_a[wpu_gfx_hgr_byte_offset(0,0)] & 0x80) == 0,
            "palette bit clear for index 8"); }
    /* A2-4279 edge/page/mode tests + A2-4286 bounds/negative controls */
    test_right_edge();
    test_span_modes();
    test_span_bounds();
    run_dual_page_scene("wireframe-torus32", 0, torus, cube);
    run_dual_page_scene("solid-torus32", 1, torus, cube);
    run_dual_page_scene("solid-cube", 2, torus, cube);
    run_dual_page_scene("maze", 3, torus, cube);
    test_occlusion_dual_page(torus, cube);
    test_stale_trails_dual_page();
    /* 32-frame scenes + old benchmark table + 8-mode gap sweep */
    run32("wireframe-torus32", torus, 0, &b_wire);
    run32("solid-torus32", torus, 1, &b_solid);
    run32("solid-cube", cube, 1, &b_cube);
    run32("maze", 0, 2, &b_maze);
    run_span_sweep(torus, cube);
    /* HAL flush path + BUSY/ERR shadow/page integrity negative controls */
    test_hal_submit_integrity(torus);
    test_canonical_scanlines_and_commit();
    /* benchmark table (HOST span bytes; FPS ceilings are MODELED below) */
    printf("BENCH wireframe-torus32 avg_span_bytes=%.1f max=%zu ratio_vs_8192=%.4f\n", (double)b_wire.total_span_bytes/32, b_wire.max_frame, b_wire.avg_ratio_hgr);
    printf("BENCH solid-torus32 avg_span_bytes=%.1f max=%zu ratio_vs_8192=%.4f\n", (double)b_solid.total_span_bytes/32, b_solid.max_frame, b_solid.avg_ratio_hgr);
    printf("BENCH solid-cube avg_span_bytes=%.1f max=%zu ratio_vs_8192=%.4f\n", (double)b_cube.total_span_bytes/32, b_cube.max_frame, b_cube.avg_ratio_hgr);
    printf("BENCH maze avg_span_bytes=%.1f max=%zu ratio_vs_8192=%.4f\n", (double)b_maze.total_span_bytes/32, b_maze.max_frame, b_maze.avg_ratio_hgr);
    /* Modeled ceilings: RP2350@150MHz render budget 1.5M cycles/frame (10ms)
     * is an ASSUMPTION (Trusted/modeled, not measured on silicon);
     * transfer budgets: A2Pico2 Slot-1 modeled 2000 B/ms?? documented as
     * bytes/us assumptions: slot1 2.0 B/us, CoGS 1.0 B/us, stock 65C02
     * FLUSH_SPANS 0.128 B/us (~7.8us/B at 1.023MHz). FPS = 1/(render+transfer). */
    {
        double render_ms = 10.0, wire = (double)b_wire.total_span_bytes/32;
        double t_s1 = wire/2000.0, t_cogs = wire/1000.0, t_stock = wire/128.0;
        printf("MODELED wireframe-torus32 render_ms=%.1f slot1_transfer_ms=%.2f fps=%.1f cogs_transfer_ms=%.2f fps=%.1f stock65c02_transfer_ms=%.2f fps=%.1f\n",
               render_ms, t_s1, 1000.0/(render_ms+t_s1), t_cogs, 1000.0/(render_ms+t_cogs), t_stock, 1000.0/(render_ms+t_stock));
        printf("MODELED note both single-buffered ceilings above; async double-buffered ceiling = max(render,transfer) bound: slot1 fps=%.1f cogs fps=%.1f\n",
               1000.0/(render_ms>t_s1?render_ms:t_s1), 1000.0/(render_ms>t_cogs?render_ms:t_cogs));
    }
    printf("CTX_BYTES %zu\n", wpu_gfx_ctx_bytes());
    if (fails) { printf("RESULT FAIL %d\n", fails); return 1; }
    printf("RESULT PASS\n"); return 0;
}

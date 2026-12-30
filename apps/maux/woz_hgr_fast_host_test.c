/* woz_hgr_fast_host_test.c -- host parity/clear unit suite for
 * woz_hgr_fast.h (A2-4312, gh#110/gh#118).  Plain and ASan/UBSan builds.
 *
 * Verifies bit-for-bit pixel parity of woz_hgr_line_fast[_ex] against
 * woz_hgr_line[_ex] across 8,000+ vectors (all 8 octants, x=0/6/7/255/256/279,
 * reversed endpoints, zero-length, clipped/out-of-viewport, bounds rejection,
 * ON/erase and bit7 KEEP/SET/CLEAR), bounding-box clear coverage, and
 * 32+ rotating torus32/cube double-buffered frames (both Page 1 and Page 2)
 * identical to full-page clear with all 512 screen-hole sentinels intact.
 */
#include <stdio.h>
#include <string.h>

#include "woz_hgr.h"
#include "woz_hgr_fast.h"
#include "wozgl.h"

static int g_fail;
static long g_checks;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

static int is_hole_off(int off)
{
    return (off & 0x7F) >= WOZ_HGR_HOLE_BASE;
}

static void check_visible_zero(const uint8_t *pg)
{
    int y, x;

    for (y = 0; y < (int)WOZ_HGR_ROWS; ++y) {
        const uint8_t *row = pg + woz_hgr_row_off[y];
        for (x = 0; x < (int)WOZ_HGR_ROW_BYTES; ++x)
            CHECK(row[x] == 0u);
    }
}

static void test_bbox_and_clear_basics(void)
{
    static uint8_t pg[WOZ_HGR_BYTES], ref[WOZ_HGR_BYTES];
    woz_hgr_bbox_t box;
    int i;

    CHECK(sizeof(woz_hgr_bbox_t) == 4u);
    woz_hgr_bbox_reset(&box);
    CHECK(woz_hgr_bbox_is_empty(&box));
    CHECK(woz_hgr_bbox_is_empty(NULL));
    woz_hgr_bbox_add_point(&box, 255, 64);
    CHECK(!woz_hgr_bbox_is_empty(&box));
    CHECK(box.min_xb == 36u && box.max_xb == 36u);
    CHECK(box.min_y == 64u && box.max_y == 64u);
    /* Out-of-range points are ignored. */
    woz_hgr_bbox_add_point(&box, -1, 64);
    woz_hgr_bbox_add_point(&box, 280, 64);
    woz_hgr_bbox_add_point(&box, 255, -1);
    woz_hgr_bbox_add_point(&box, 255, 192);
    woz_hgr_bbox_add_point(NULL, 1, 1);
    CHECK(box.min_xb == 36u && box.max_xb == 36u);
    CHECK(box.min_y == 64u && box.max_y == 64u);
    /* Reversed + clipped span grows the box conservatively. */
    woz_hgr_bbox_add_span(&box, 300, -40, 500, -50);
    CHECK(box.min_xb == 0u && box.max_xb == 39u);
    CHECK(box.min_y == 0u && box.max_y == 191u);
    /* Zero-length span at x=0/6/7/255/256/279 columns. */
    {
        static const struct { int x; uint8_t xb; } xs[] = {
            { 0, 0 }, { 6, 0 }, { 7, 1 }, { 255, 36 }, { 256, 36 }, { 279, 39 }
        };
        unsigned k;
        for (k = 0; k < sizeof(xs) / sizeof(xs[0]); ++k) {
            woz_hgr_bbox_reset(&box);
            woz_hgr_bbox_add_point(&box, xs[k].x, 7);
            CHECK(box.min_xb == xs[k].xb && box.max_xb == xs[k].xb);
            CHECK(box.min_y == 7u && box.max_y == 7u);
        }
    }

    /* clear_visible_fast bit-exact vs woz_hgr_clear_page, holes intact. */
    woz_hgr_hole_init(pg, 0x77u);
    memcpy(ref, pg, sizeof(pg));
    woz_hgr_clear_page(ref);
    woz_hgr_clear_visible_fast(pg);
    CHECK(memcmp(pg, ref, sizeof(pg)) == 0);
    CHECK(woz_hgr_holes_intact(pg));

    /* clear_bbox clears only [min_xb..max_xb] x [min_y..max_y]. */
    woz_hgr_hole_init(pg, 0x55u);
    woz_hgr_hole_init(ref, 0x55u);
    woz_hgr_bbox_reset(&box);
    woz_hgr_bbox_add_span(&box, 255, 279, 64, 128);
    CHECK(box.min_xb == 36u && box.max_xb == 39u);
    CHECK(box.min_y == 64u && box.max_y == 128u);
    woz_hgr_clear_bbox(pg, &box);
    {
        int y, x;
        for (y = 0; y < (int)WOZ_HGR_ROWS; ++y) {
            const uint8_t *row = pg + woz_hgr_row_off[y];
            for (x = 0; x < (int)WOZ_HGR_ROW_BYTES; ++x) {
                uint8_t want = (y >= 64 && y <= 128 && x >= 36 && x <= 39)
                                   ? 0u : 0x55u;
                CHECK(row[x] == want);
            }
        }
    }
    CHECK(woz_hgr_holes_intact(pg));

    /* Empty box clear is a no-op; NULL args are safe. */
    memcpy(ref, pg, sizeof(pg));
    woz_hgr_bbox_reset(&box);
    woz_hgr_clear_bbox(pg, &box);
    CHECK(memcmp(pg, ref, sizeof(pg)) == 0);
    woz_hgr_clear_bbox(NULL, &box);
    woz_hgr_clear_bbox(pg, NULL);
    woz_hgr_bbox_add_span(NULL, 0, 1, 0, 1);
    woz_hgr_bbox_reset(NULL);
    CHECK(woz_hgr_holes_intact(pg));

    /* Screen holes remain the 0xA5^off sentinel about every visible byte. */
    woz_hgr_hole_init(pg, 0u);
    for (i = 0; i < (int)WOZ_HGR_BYTES; ++i) {
        if (is_hole_off(i))
            CHECK(pg[i] == woz_hgr_hole_sentinel(i));
    }
    CHECK(woz_hgr_holes_intact(pg));
}

static long g_vectors;
static long g_bit7_vectors;

/* One parity vector: ref uses woz_hgr_line_ex, fast uses woz_hgr_line_fast_ex. */
static void parity_vector(int x0, int y0, int x1, int y1, int on, uint8_t bit7,
                          uint8_t fill, int check_box)
{
    static uint8_t ref[WOZ_HGR_BYTES], fast[WOZ_HGR_BYTES];
    woz_hgr_bbox_t box;

    woz_hgr_hole_init(ref, fill);
    woz_hgr_hole_init(fast, fill);
    woz_hgr_bbox_reset(&box);
    woz_hgr_line_ex(ref, x0, y0, x1, y1, on, bit7);
    woz_hgr_line_fast_ex(fast, x0, y0, x1, y1, on, bit7, &box);
    CHECK(memcmp(ref, fast, WOZ_HGR_BYTES) == 0);
    CHECK(woz_hgr_holes_intact(fast));
    if (check_box) {
        /* With a zero visible fill, clearing the box must restore every
         * visible byte to zero (the box is a superset of all touched bytes). */
        static uint8_t p0[WOZ_HGR_BYTES];
        woz_hgr_hole_init(p0, 0u);
        woz_hgr_bbox_reset(&box);
        woz_hgr_line_fast_ex(p0, x0, y0, x1, y1, on, bit7, &box);
        CHECK(woz_hgr_holes_intact(p0));
        woz_hgr_clear_bbox(p0, &box);
        CHECK(woz_hgr_holes_intact(p0));
        check_visible_zero(p0);
    }
}

static void test_line_parity_vectors(void)
{
    static const int xs_core[] = { 0, 6, 7, 13, 139, 254, 255, 256, 279 };
    static const int ys_core[] = { 0, 7, 8, 63, 64, 127, 128, 191 };
    static const int xs_clip[] = {
        -1024, -40, -1, 0, 7, 279, 280, 300, 1303
    };
    static const int ys_clip[] = {
        -1024, -40, -1, 0, 8, 191, 192, 300, 1215
    };
    static const int xs_b7[] = { -1, 0, 6, 7, 13, 139, 254, 255, 256, 279, 280 };
    static const int ys_b7[] = { -1, 0, 7, 8, 64, 127, 128, 191, 192 };
    unsigned a, b, c, d;

    /* Core grid: 72 x 72 = 5,184 vectors (all octants, reversed, zero-length,
     * x=0/6/7/255/256/279 markers). */
    for (a = 0; a < sizeof(xs_core) / sizeof(xs_core[0]); ++a) {
        for (b = 0; b < sizeof(ys_core) / sizeof(ys_core[0]); ++b) {
            for (c = 0; c < sizeof(xs_core) / sizeof(xs_core[0]); ++c) {
                for (d = 0; d < sizeof(ys_core) / sizeof(ys_core[0]); ++d) {
                    parity_vector(xs_core[a], ys_core[b],
                                  xs_core[c], ys_core[d],
                                  1, WOZ_HGR_BIT7_KEEP,
                                  ((a + b + c + d) & 1u) ? 0x55u : 0x00u,
                                  ((a + c) % 7u) == 0u);
                    g_vectors++;
                }
            }
        }
    }
    /* Clipped/out-of-viewport grid: 81 x 81 = 6,561 vectors. */
    for (a = 0; a < sizeof(xs_clip) / sizeof(xs_clip[0]); ++a) {
        for (b = 0; b < sizeof(ys_clip) / sizeof(ys_clip[0]); ++b) {
            for (c = 0; c < sizeof(xs_clip) / sizeof(xs_clip[0]); ++c) {
                for (d = 0; d < sizeof(ys_clip) / sizeof(ys_clip[0]); ++d) {
                    parity_vector(xs_clip[a], ys_clip[b],
                                  xs_clip[c], ys_clip[d],
                                  1, WOZ_HGR_BIT7_KEEP, 0xAAu, 0);
                    g_vectors++;
                }
            }
        }
    }
    /* Conservative bound rejection (-1025/1304/1216 and beyond). */
    {
        static const int xrej[] = { -1025, -2000, 1304, 2000 };
        static const int yrej[] = { -1025, -2000, 1216, 2000 };
        for (a = 0; a < sizeof(xrej) / sizeof(xrej[0]); ++a) {
            parity_vector(xrej[a], 10, 20, 20, 1, WOZ_HGR_BIT7_KEEP, 0x11u, 0);
            parity_vector(10, yrej[a], 20, 20, 1, WOZ_HGR_BIT7_KEEP, 0x11u, 0);
            parity_vector(10, 10, xrej[a], 20, 1, WOZ_HGR_BIT7_KEEP, 0x11u, 0);
            parity_vector(10, 10, 20, yrej[a], 1, WOZ_HGR_BIT7_KEEP, 0x11u, 0);
            g_vectors += 4;
        }
    }
    /* ON/erase x bit7 KEEP/SET/CLEAR over the 99 x 99 point set (9,801
     * vectors per mode). */
    {
        static const uint8_t b7v[3] = {
            WOZ_HGR_BIT7_KEEP, WOZ_HGR_BIT7_SET, WOZ_HGR_BIT7_CLEAR
        };
        const unsigned nxp = sizeof(xs_b7) / sizeof(xs_b7[0]);
        const unsigned nyp = sizeof(ys_b7) / sizeof(ys_b7[0]);
        unsigned on_i, b7_i, pa, pb;

        for (on_i = 0; on_i < 2u; ++on_i) {
            for (b7_i = 0; b7_i < 3u; ++b7_i) {
                for (pa = 0; pa < nxp * nyp; ++pa) {
                    int x0 = xs_b7[pa % nxp];
                    int y0 = ys_b7[pa / nxp];
                    for (pb = 0; pb < nxp * nyp; ++pb) {
                        int x1 = xs_b7[pb % nxp];
                        int y1 = ys_b7[pb / nxp];
                        parity_vector(x0, y0, x1, y1,
                                      (int)on_i, b7v[b7_i], 0x3Cu,
                                      (pb % 97u) == 0u);
                        g_bit7_vectors++;
                    }
                }
            }
        }
    }
    CHECK(g_vectors >= 8000);
    CHECK(g_bit7_vectors >= 8000);
}

/* ---- 32+ rotating torus32 / cube double-buffered frames ---- */

static uint8_t g_ref[2][WOZ_HGR_BYTES];
static uint8_t g_fast[2][WOZ_HGR_BYTES];
static woz_hgr_bbox_t g_box[2];
static uint8_t g_valid[2];
static uint8_t g_target;

static int t_init(void) { return 0; }

static void t_begin(void)
{
    woz_hgr_clear_page(g_ref[g_target]);
    if (g_valid[g_target]) {
        woz_hgr_clear_bbox(g_fast[g_target], &g_box[g_target]);
    } else {
        woz_hgr_clear_visible_fast(g_fast[g_target]);
        g_valid[g_target] = 1u;
    }
    woz_hgr_bbox_reset(&g_box[g_target]);
}

static void t_edge(int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                   uint8_t depth)
{
    (void)depth;
    woz_hgr_line(g_ref[g_target], (int)x0, (int)y0, (int)x1, (int)y1);
    woz_hgr_line_fast(g_fast[g_target], (int)x0, (int)y0, (int)x1, (int)y1,
                      &g_box[g_target]);
}

static void t_vertex(int16_t x, int16_t y, uint8_t depth)
{
    (void)depth;
    woz_hgr_plot(g_ref[g_target], (int)x, (int)y);
    woz_hgr_plot(g_fast[g_target], (int)x, (int)y);
    woz_hgr_bbox_add_point(&g_box[g_target], (int)x, (int)y);
}

static void t_hud(const char *line) { (void)line; }
static int t_end(void) { return 0; }
static void t_shutdown(void) { }

static const woz_backend_t t_backend = {
    "hgr-fast-test", WOZ_HGR_PIXELS_X, WOZ_HGR_ROWS, 1, 1,
    t_init, t_begin, t_edge, t_vertex, t_hud, t_end, t_shutdown
};

static void run_double_buffer(uint8_t mesh_idx, uint16_t frames,
                              uint8_t start_page)
{
    woz_state_t st;
    wz_mesh_t mh;
    uint16_t i;

    woz_hgr_hole_init(g_ref[0], 0u);
    woz_hgr_hole_init(g_ref[1], 0u);
    woz_hgr_hole_init(g_fast[0], 0u);
    woz_hgr_hole_init(g_fast[1], 0u);
    woz_hgr_bbox_reset(&g_box[0]);
    woz_hgr_bbox_reset(&g_box[1]);
    g_valid[0] = 0u;
    g_valid[1] = 0u;
    g_target = 0u;
    woz_init(&st);
    CHECK(wzInit(&t_backend, NULL, "hgr-fast-test") == WZ_OK);
    CHECK(wzSetGeometry(WZ_GEOM_CPU) == WZ_OK);
    mh = wzUploadMesh(wpu_geom_meshes[mesh_idx].nv,
                      wpu_geom_meshes[mesh_idx].v,
                      wpu_geom_meshes[mesh_idx].ne,
                      wpu_geom_meshes[mesh_idx].e);
    CHECK(mh != 0);
    for (i = 0u; i < frames; ++i) {
        g_target = (uint8_t)(((start_page - 1u) + i) & 1u);
        wzLoadIdentity();
        CHECK(wzRotatex(st.ax, 1, 0, 0) == WZ_OK);
        CHECK(wzRotatex(st.ay, 0, 1, 0) == WZ_OK);
        CHECK(wzRotatex(st.az, 0, 0, 1) == WZ_OK);
        wzColor3ub(255, 255, 255);
        wzClear();
        CHECK(wzDrawMesh(mh, WZ_LINES) == WZ_OK);
        wzSwapBuffers();
        CHECK(memcmp(g_ref[0], g_fast[0], WOZ_HGR_BYTES) == 0);
        CHECK(memcmp(g_ref[1], g_fast[1], WOZ_HGR_BYTES) == 0);
        CHECK(woz_hgr_holes_intact(g_ref[0]));
        CHECK(woz_hgr_holes_intact(g_ref[1]));
        CHECK(woz_hgr_holes_intact(g_fast[0]));
        CHECK(woz_hgr_holes_intact(g_fast[1]));
        woz_advance(&st);
    }
    CHECK(wzFreeMesh(mh) == WZ_OK);
    wzShutdown();
    /* At least one pixel must be set somewhere in the final pages. */
    {
        int k, nz = 0;
        for (k = 0; k < (int)WOZ_HGR_BYTES; ++k) {
            if (!is_hole_off(k) && g_fast[0][k] != 0u)
                nz++;
            if (!is_hole_off(k) && g_fast[1][k] != 0u)
                nz++;
        }
        CHECK(nz > 0);
    }
}

static void test_double_buffer_frames(void)
{
    run_double_buffer(2u, 40u, 1u); /* torus32, 40 rotating frames page 1 -> 2 */
    run_double_buffer(0u, 40u, 2u); /* cube, 40 rotating frames page 2 -> 1 */
}

int main(void)
{
    test_bbox_and_clear_basics();
    test_line_parity_vectors();
    test_double_buffer_frames();
    if (g_fail == 0) {
        printf("WOZ_HGR_FAST_HOST PASS (%ld checks, %ld parity vectors, "
               "%ld bit7 vectors)\n", g_checks, g_vectors, g_bit7_vectors);
        return 0;
    }
    fprintf(stderr, "WOZ_HGR_FAST_HOST FAIL (%d failures, %ld checks)\n",
            g_fail, g_checks);
    return 1;
}

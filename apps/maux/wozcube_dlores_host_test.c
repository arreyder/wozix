/* wozcube_dlores_host_test.c -- HOST/ASan/UBSan suite for A2-4142
 * (`--backend dlores`, 80x40 16-color Mixed-Mode Double Lo-Res behind WozGL).
 * Includes shipped wozcube.c (renamed main) with the real host WozGL WPU
 * model; exercises GPU-independent geometry, CPU==WPU pixel parity on both
 * banks, 0/64 screen holes in BOTH Main and Aux, 4x80-column HUD interleave,
 * 8-bit Bresenham reference parity, signal flag, shutdown 0xA0 clear, and
 * the 0-extra-BSS shadow union aliasing.
 *
 * Compile (ASan/UBSan + wpu-runtime host sources):
 *   gcc -std=gnu99 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
 *     -fno-sanitize-recover=all -DWOZCUBE_HOST_WPU=1 \
 *     -I apps/maux -I sdk/maux/include -I firmware/wpu-runtime/include \
 *     apps/maux/wozcube_dlores_host_test.c \
 *     firmware/wpu-runtime/src/{wpu_verify,wpu_vm,wpu_rt_host}.c -lm
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <signal.h>

#define main wozcube_program_main
#include "wozcube.c"
#undef main

static int checks;
static int failures;

static void check(int cond, const char *msg)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", msg);
        failures++;
    }
}

static void decode_hud(const uint8_t *aux, const uint8_t *main,
                       int hud_row, char out[81])
{
    int off = woz_lores_row_off[20 + hud_row];
    int x;
    for (x = 0; x < 80; ++x) {
        uint8_t b = (x & 1) ? main[off + (x >> 1)] : aux[off + (x >> 1)];
        out[x] = (char)(b & 0x7Fu);
    }
    out[80] = '\0';
}

static void expect_hud(const uint8_t *aux, const uint8_t *main,
                       int hud_row, const char *want, const char *label)
{
    int off = woz_lores_row_off[20 + hud_row];
    char got[81], exp[81];
    int i, n = (int)strlen(want);

    decode_hud(aux, main, hud_row, got);
    for (i = 0; i < 80; ++i)
        exp[i] = i < n ? want[i] : ' ';
    exp[80] = '\0';
    check(memcmp(got, exp, 81) == 0, label);
    if (memcmp(got, exp, 81) != 0)
        printf("  HUD row %d got '%s' want '%s'\n", hud_row, got, exp);
    for (i = 0; i < 40; ++i) {
        if (!(aux[off + i] & 0x80u) || !(main[off + i] & 0x80u)) {
            check(0, "HUD 80-col high-bit text/pad in both banks");
            break;
        }
    }
}

static void decode_hud_lores(const uint8_t *page, int hud_row, char out[41])
{
    int off = woz_lores_row_off[20 + hud_row];
    int x;
    for (x = 0; x < 40; ++x)
        out[x] = (char)(page[off + x] & 0x7Fu);
    out[40] = '\0';
}

static void expect_hud_lores(const uint8_t *page, int hud_row,
                             const char *want, const char *label)
{
    int off = woz_lores_row_off[20 + hud_row];
    char got[41], exp[41];
    int i, n = (int)strlen(want);

    decode_hud_lores(page, hud_row, got);
    for (i = 0; i < 40; ++i)
        exp[i] = i < n ? want[i] : ' ';
    exp[40] = '\0';
    check(memcmp(got, exp, 41) == 0, label);
    if (memcmp(got, exp, 41) != 0)
        printf("  LORES HUD row %d got '%s' want '%s'\n", hud_row, got, exp);
    for (i = 0; i < 40; ++i) {
        if (!(page[off + i] & 0x80u)) {
            check(0, "Lo-Res HUD high-bit text/pad on 40 cols");
            break;
        }
    }
}

static void copy_gfx_lores(const uint8_t *page, uint8_t out[800])
{
    int r;
    for (r = 0; r < 20; ++r)
        memcpy(out + r * 40, page + woz_lores_row_off[r], 40);
}

static void copy_gfx(const uint8_t *aux, const uint8_t *main,
                     uint8_t out_aux[800], uint8_t out_main[800])
{
    int r;
    for (r = 0; r < 20; ++r) {
        memcpy(out_aux + r * 40, aux + woz_lores_row_off[r], 40);
        memcpy(out_main + r * 40, main + woz_lores_row_off[r], 40);
    }
}

static int count_bank_nonzero(const uint8_t *page)
{
    int r, x, n = 0;
    for (r = 0; r < 20; ++r) {
        const uint8_t *row = page + woz_lores_row_off[r];
        for (x = 0; x < 40; ++x)
            if (row[x] != 0)
                n++;
    }
    return n;
}

static void note_palette(const uint8_t *aux, const uint8_t *main, int seen[16])
{
    int r, x;
    for (r = 0; r < 20; ++r) {
        const uint8_t *arow = aux + woz_lores_row_off[r];
        const uint8_t *mrow = main + woz_lores_row_off[r];
        for (x = 0; x < 40; ++x) {
            seen[woz_dlores_aux_to_main_color((uint8_t)(arow[x] & 0x0Fu))]++;
            seen[woz_dlores_aux_to_main_color((uint8_t)(arow[x] >> 4))]++;
            seen[mrow[x] & 0x0Fu]++;
            seen[mrow[x] >> 4]++;
        }
    }
}

static int setup_run_mode(int with_wpu, int mesh, int mode)
{
    uint8_t k;
    const woz_backend_t *be = (mode == 2) ? &woz_dlores_backend
                                          : &woz_lores_fast_backend;

    g_lores = mode;
    g_ascii = 0;
    g_mesh = (uint8_t)mesh;
    g_req_engine = (uint8_t)(with_wpu ? ENG_WPU : ENG_CPU);
    g_wpu_reason = WZW_ABSENT;
    for (k = 0; k < WPU_GEOM_MESH_COUNT; ++k) {
        g_fps[k][0] = 0;
        g_fps[k][1] = 0;
    }
    if (wzInit(be, present_cb, "direct-page1") != WZ_OK)
        return 0;
    for (k = 0; k < WPU_GEOM_MESH_COUNT; ++k) {
        g_handle[k] = wzUploadMesh(wpu_geom_meshes[k].nv, wpu_geom_meshes[k].v,
                                   wpu_geom_meshes[k].ne, wpu_geom_meshes[k].e);
        if (!g_handle[k]) return 0;
    }
    if (with_wpu) {
        g_wpu_reason = (uint8_t)wzw_attach();
        if (g_wpu_reason != WZW_OK) return 0;
        if (wzSetGeometry(WZ_GEOM_WPU) != WZ_OK) return 0;
    }
    return 1;
}

static int setup_run(int with_wpu, int mesh)
{
    return setup_run_mode(with_wpu, mesh, 2);
}

static void finish_run(void)
{
    wzw_detach();
    wzShutdown();
}

static void test_holes_initialized(void)
{
    int b, j, n = 0;

    check(setup_run(0, 0), "setup for sentinel pages check");
    for (b = 0; b < 8; ++b) {
        for (j = 0; j < 8; ++j) {
            int off = woz_dlores_host_hole_offset(b, j);
            uint8_t s = woz_dlores_host_hole_sentinel(off);
            if (woz_dlores_host_aux[off] != s ||
                woz_dlores_host_main[off] != s)
                check(0, "both host bank hole sentinels initialized");
            n += 2;
        }
    }
    check(n == 128, "128 host screen-hole sentinels (64 per bank)");
    check(woz_dlores_host_holes_intact(), "Main+Aux holes intact after init");
    check(count_bank_nonzero(woz_dlores_host_aux) == 0 &&
          count_bank_nonzero(woz_dlores_host_main) == 0,
          "both host bank graphics clear before first frame");
    finish_run();
}

static void test_speedup_hud(void)
{
    woz_state_t st;

    check(setup_run(0, 0), "speedup setup");
    g_fps[0][0] = 100;
    g_fps[0][1] = 137;
    woz_init(&st);
    st.frame = 5;
    check(woz_frame(&st, 60u) == WZ_OK, "speedup frame WZ_OK");
    expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 1,
               "FPS:6.0  SPEEDUP:1.37x  F:5",
               "nonzero speedup HUD line 1 (x.xx)");
    finish_run();
}

static void test_mesh(int mesh, int seen[16])
{
    const wpu_geom_mesh_t *m = &wpu_geom_meshes[mesh];
    static const uint8_t poses[2][3] = { {0, 0, 0}, {37, 91, 13} };
    int p;

    for (p = 0; p < 2; ++p) {
        woz_state_t st;
        static uint8_t ca[800], cm[800], wa[800], wm[800];
        char want[112];
        uint32_t frame_no = (uint32_t)(10 + p * 7 + mesh);

        check(setup_run(0, mesh), "CPU setup");
        check(woz_dlores_host_holes_intact(), "CPU holes intact after init");
        woz_init(&st);
        st.ax = poses[p][0]; st.ay = poses[p][1]; st.az = poses[p][2];
        st.frame = frame_no;
        check(woz_frame(&st, 60u) == WZ_OK, "CPU frame WZ_OK");
        copy_gfx(woz_dlores_host_aux, woz_dlores_host_main, ca, cm);
        note_palette(woz_dlores_host_aux, woz_dlores_host_main, seen);

        snprintf(want, sizeof want, "WOZCUBE DLORES %s ENG:CPU", m->name);
        expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 0, want,
                   "CPU HUD line 0 (80-col padded)");
        snprintf(want, sizeof want, "FPS:6.0  SPEEDUP:0.00x  F:%lu",
                 (unsigned long)frame_no);
        expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 1, want,
                   "CPU HUD line 1 (80-col padded)");
        expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 2,
                   "WPU:WPU_ABSENT IN:0 OUT:0", "CPU HUD line 2");
        expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 3,
                   "[w]CPU/WPU [m]MESH [+/-]SPD [q]QUIT",
                   "CPU HUD line 3");
        check(count_bank_nonzero(woz_dlores_host_aux) > 0 &&
              count_bank_nonzero(woz_dlores_host_main) > 0,
              "CPU frame drew pixels in BOTH banks");
        check(wz.st.bytes_in == 0 && wz.st.bytes_out == 0,
              "CPU frame zero WPU bytes");
        check(woz_dlores_host_holes_intact(), "CPU frame 0/64 holes BOTH banks");
        finish_run();

        check(setup_run(1, mesh), "WPU setup");
        check(woz_dlores_host_holes_intact(), "WPU holes intact after init");
        woz_init(&st);
        st.ax = poses[p][0]; st.ay = poses[p][1]; st.az = poses[p][2];
        st.frame = frame_no;
        check(woz_frame(&st, 60u) == WZ_OK, "WPU frame WZ_OK");
        copy_gfx(woz_dlores_host_aux, woz_dlores_host_main, wa, wm);
        note_palette(woz_dlores_host_aux, woz_dlores_host_main, seen);
        check(memcmp(ca, wa, sizeof ca) == 0 && memcmp(cm, wm, sizeof cm) == 0,
              "CPU == WPU 80x40 Double Lo-Res pixels exact in BOTH banks");
        check(wz.st.bytes_in == 12u && wz.st.bytes_out == (uint32_t)(4u * m->nv),
              "WPU frame byte accounting");
        check(woz_dlores_host_holes_intact(), "WPU frame 0/64 holes BOTH banks");

        snprintf(want, sizeof want, "WOZCUBE DLORES %s ENG:WPU", m->name);
        expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 0, want,
                   "WPU HUD line 0");
        snprintf(want, sizeof want, "FPS:6.0  SPEEDUP:0.00x  F:%lu",
                 (unsigned long)frame_no);
        expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 1, want,
                   "WPU HUD line 1");
        snprintf(want, sizeof want, "WPU:OK IN:12 OUT:%lu",
                 (unsigned long)(4u * m->nv));
        expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 2, want,
                   "WPU HUD line 2");
        expect_hud(woz_dlores_host_aux, woz_dlores_host_main, 3,
                   "[w]CPU/WPU [m]MESH [+/-]SPD [q]QUIT", "WPU HUD line 3");
        finish_run();
    }
}

static void ref_plot(uint8_t aux[800], uint8_t main[800], int x, int y, int c)
{
    uint8_t *p;
    uint8_t v = (uint8_t)(c & 15);
    if (x & 1) {
        p = main + (y >> 1) * 40 + (x >> 1);
    } else {
        p = aux + (y >> 1) * 40 + (x >> 1);
        v = woz_dlores_aux_color_for(v);
    }
    if (y & 1) *p = (uint8_t)((*p & 0x0Fu) | (v << 4));
    else       *p = (uint8_t)((*p & 0xF0u) | v);
}

static void ref_line(uint8_t aux[800], uint8_t main[800],
                     int x0, int y0, int x1, int y1, int c)
{
    int x = x0, y = y0, dx = x1 - x0, dy = y1 - y0;
    int sx = x1 >= x0 ? 1 : -1, sy = y1 >= y0 ? 1 : -1;
    int err, steps;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    err = dx - dy;
    steps = dx > dy ? dx : dy;
    for (;;) {
        int e2;
        ref_plot(aux, main, x, y, c);
        if (steps == 0) break;
        --steps;
        e2 = err * 2;
        if (e2 > -dy) { err -= dy; x += sx; }
        if (e2 < dx) { err += dx; y += sy; }
    }
}

static void test_shadow_engine_parity(void)
{
    static uint8_t raux[800], rmain[800];
    int r, x;

    check((const uint8_t *)woz_dlores_aux == (const uint8_t *)woz_ascii_buf &&
          (const uint8_t *)woz_dlores_main ==
          (const uint8_t *)woz_dlores_raw + 800,
          "Double Lo-Res shadows alias woz_ascii_buf union (0 extra BSS)");
    check(sizeof(woz_ascii_lores_shared) == 1944u &&
          sizeof woz_ascii_lores_shared.dlores == 1600u &&
          sizeof woz_ascii_lores_shared.dlores_raw == 1600u,
          "union 1944 B / shadow 1600 B / dlores_raw 1600 B");
    check(setup_run(0, 0), "parity setup");
    memset(raux, 0, sizeof raux);
    memset(rmain, 0, sizeof rmain);
    ref_line(raux, rmain, 0, 0, 79, 39, wozcube_lores_edge_color(2));
    ref_line(raux, rmain, 79, 0, 0, 39, wozcube_lores_edge_color(1));
    ref_line(raux, rmain, 5, 5, 70, 30, wozcube_lores_edge_color(0));
    ref_plot(raux, rmain, 12, 34, wozcube_lores_vertex_color(2));
    ref_plot(raux, rmain, 7, 39, wozcube_lores_vertex_color(1));
    wozcube_color_begin();
    wozcube_color_draw_edge(0, 0, 79, 39, 2);
    wozcube_color_draw_edge(79, 0, 0, 39, 1);
    wozcube_color_draw_edge(5, 5, 70, 30, 0);
    wozcube_color_draw_vertex(12, 34, 2);
    wozcube_color_draw_vertex(7, 39, 1);
    wozcube_color_end();
    for (r = 0; r < 20; ++r) {
        for (x = 0; x < 40; ++x) {
            int off = woz_lores_row_off[r] + x;
            check(woz_dlores_host_aux[off] == raux[r * 40 + x] &&
                  woz_dlores_host_main[off] == rmain[r * 40 + x],
                  "8-bit shadow edge/vertex parity in Aux and Main");
        }
    }
    check(woz_dlores_host_holes_intact(), "shadow parity preserves 64 holes/bank");
    finish_run();
}

static void test_shutdown_clears(void)
{
    woz_state_t st;
    int r, x, bad = 0;

    check(setup_run(0, 0), "shutdown setup");
    woz_init(&st);
    check(woz_frame(&st, 60u) == WZ_OK, "shutdown frame WZ_OK");
    finish_run();
    for (r = 0; r < 24; ++r) {
        int off = woz_lores_row_off[r];
        for (x = 0; x < 40; ++x) {
            if (woz_dlores_host_aux[off + x] != 0xA0u ||
                woz_dlores_host_main[off + x] != 0xA0u)
                bad++;
        }
    }
    check(bad == 0, "shutdown clears rows 0..23 to 0xA0 in BOTH banks");
    check(woz_dlores_host_holes_intact(), "shutdown preserves 0/64 holes BOTH banks");
}

static void test_lores_fast_backend(void)
{
    static uint8_t c0[800], w0[800];
    woz_state_t st;
    int mesh;

    for (mesh = 0; mesh < (int)WPU_GEOM_MESH_COUNT; ++mesh) {
        const wpu_geom_mesh_t *m = &wpu_geom_meshes[mesh];
        char want[64];
        uint32_t frame_no = (uint32_t)(30 + mesh);

        check(setup_run_mode(0, mesh, 1), "Lo-Res fast CPU setup");
        check(woz_lores_host_holes_intact(), "Lo-Res CPU holes intact");
        woz_init(&st);
        st.frame = frame_no;
        check(woz_frame(&st, 60u) == WZ_OK, "Lo-Res CPU frame WZ_OK");
        copy_gfx_lores(woz_lores_host_page, c0);
        snprintf(want, sizeof want, "WOZCUBE LORES %s ENG:CPU", m->name);
        expect_hud_lores(woz_lores_host_page, 0, want,
                         "Lo-Res CPU HUD line 0 (40-col padded)");
        snprintf(want, sizeof want, "FPS:6.0  SPEEDUP:0.00x  F:%lu",
                 (unsigned long)frame_no);
        expect_hud_lores(woz_lores_host_page, 1, want,
                         "Lo-Res CPU HUD line 1");
        expect_hud_lores(woz_lores_host_page, 2,
                         "WPU:WPU_ABSENT IN:0 OUT:0",
                         "Lo-Res CPU HUD line 2");
        expect_hud_lores(woz_lores_host_page, 3,
                         "[w]CPU/WPU [m]MESH [+/-]SPD [q]QUIT",
                         "Lo-Res CPU HUD line 3");
        check(count_bank_nonzero(woz_lores_host_page) > 0,
              "Lo-Res CPU frame drew pixels");
        check(wz.st.bytes_in == 0 && wz.st.bytes_out == 0,
              "Lo-Res CPU frame zero WPU bytes");
        check(woz_lores_host_holes_intact(), "Lo-Res CPU 0/64 holes");
        finish_run();

        check(setup_run_mode(1, mesh, 1), "Lo-Res fast WPU setup");
        check(woz_lores_host_holes_intact(), "Lo-Res WPU holes intact");
        woz_init(&st);
        st.frame = frame_no;
        check(woz_frame(&st, 60u) == WZ_OK, "Lo-Res WPU frame WZ_OK");
        copy_gfx_lores(woz_lores_host_page, w0);
        check(memcmp(c0, w0, sizeof c0) == 0,
              "CPU == WPU 40x40 Lo-Res pixels exact");
        check(wz.st.bytes_in == 12u &&
              wz.st.bytes_out == (uint32_t)(4u * m->nv),
              "Lo-Res WPU frame byte accounting");
        check(woz_lores_host_holes_intact(), "Lo-Res WPU 0/64 holes");
        snprintf(want, sizeof want, "WOZCUBE LORES %s ENG:WPU", m->name);
        expect_hud_lores(woz_lores_host_page, 0, want,
                         "Lo-Res WPU HUD line 0");
        finish_run();
    }
}

static void ref_plot_lores(uint8_t page[800], int x, int y, int c)
{
    uint8_t *p = page + (y >> 1) * 40 + x;
    uint8_t v = (uint8_t)(c & 15);
    if (y & 1)
        *p = (uint8_t)((*p & 0x0Fu) | (v << 4));
    else
        *p = (uint8_t)((*p & 0xF0u) | v);
}

static void ref_line_lores(uint8_t page[800], int x0, int y0,
                           int x1, int y1, int c)
{
    int x = x0, y = y0, dx = x1 - x0, dy = y1 - y0;
    int sx = x1 >= x0 ? 1 : -1, sy = y1 >= y0 ? 1 : -1;
    int err, steps;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    err = dx - dy;
    steps = dx > dy ? dx : dy;
    for (;;) {
        int e2;
        ref_plot_lores(page, x, y, c);
        if (steps == 0) break;
        --steps;
        e2 = err * 2;
        if (e2 > -dy) { err -= dy; x += sx; }
        if (e2 < dx) { err += dx; y += sy; }
    }
}

static void test_lores_shutdown_and_parity(void)
{
    static uint8_t ref[800];
    woz_state_t st;
    int r, x, bad = 0;

    check(setup_run_mode(0, 0, 1), "Lo-Res shutdown setup");
    woz_init(&st);
    check(woz_frame(&st, 60u) == WZ_OK, "Lo-Res shutdown frame WZ_OK");
    finish_run();
    for (r = 0; r < 24; ++r) {
        int off = woz_lores_row_off[r];
        for (x = 0; x < 40; ++x)
            if (woz_lores_host_page[off + x] != 0xA0u)
                bad++;
    }
    check(bad == 0, "Lo-Res shutdown clears rows 0..23 to 0xA0");
    check(woz_lores_host_holes_intact(),
          "Lo-Res shutdown preserves 0/64 screen holes");

    memset(ref, 0, sizeof ref);
    ref_line_lores(ref, 0, 0, 39, 39, wozcube_lores_edge_color(2));
    ref_line_lores(ref, 39, 0, 0, 39, wozcube_lores_edge_color(1));
    ref_line_lores(ref, 5, 5, 35, 30, wozcube_lores_edge_color(0));
    ref_plot_lores(ref, 7, 39, wozcube_lores_vertex_color(1));
    check(setup_run_mode(0, 0, 1), "Lo-Res parity setup");
    g_lores = 1;
    wozcube_color_begin();
    wozcube_color_draw_edge(0, 0, 39, 39, 2);
    wozcube_color_draw_edge(39, 0, 0, 39, 1);
    wozcube_color_draw_edge(5, 5, 35, 30, 0);
    wozcube_color_draw_vertex(7, 39, 1);
    wozcube_color_end();
    for (r = 0; r < 20; ++r) {
        int off = woz_lores_row_off[r];
        for (x = 0; x < 40; ++x)
            check(woz_lores_host_page[off + x] == ref[r * 40 + x],
                  "Lo-Res 8-bit shadow edge parity");
    }
    check(woz_lores_host_holes_intact(), "Lo-Res parity preserves 0/64 holes");
    finish_run();
}

static void fill_row(char row[WOZ_COLS + 1], const int *cols, int n, char ch)
{
    memset(row, ' ', WOZ_COLS);
    row[WOZ_COLS] = '\0';
    while (n-- > 0) {
        int c = *cols++;
        if (c >= 0 && c < WOZ_COLS)
            row[c] = ch;
    }
}

static void check_diff_change(woz_diff_t *d, int row,
                              const char *a, const char *b, const char *label)
{
    woz_diff_reset(d);
    woz_diff_begin(d, 0, 0);
    check(woz_diff_take(d, row, a) == 1, "diff base dirty");
    check(woz_diff_take(d, row, a) == 0, "diff identical suppresses");
    check(woz_diff_take(d, row, b) == 1, label);
    check(woz_diff_take(d, row, b) == 0, "diff changed settles");
    check(woz_diff_take(d, row, a) == 1, "diff return detects");
}

static void test_diff_cache(void)
{
    woz_diff_t d;
    char a[WOZ_COLS + 1], b[WOZ_COLS + 1];
    int cols[4];
    int k, row = 0;

    memset(&d, 0, sizeof d);
    woz_diff_reset(&d);
    woz_diff_begin(&d, 0, 0);
    check(woz_diff_take(&d, -1, "x") == 1 &&
          woz_diff_take(&d, WOZ_ROWS, "x") == 1, "diff invalid row dirty");

    cols[0] = 10;
    for (k = 1; k <= 4; ++k) {
        cols[0] = 10;
        fill_row(a, cols, 1, '#');
        cols[0] = 10 + 16 * k;
        fill_row(b, cols, 1, '#');
        check_diff_change(&d, row++, a, b,
                          "period-16 single-char shift detects");
    }
    cols[0] = 24; cols[1] = 40;
    fill_row(a, cols, 2, '#');
    cols[0] = 25; cols[1] = 41;
    fill_row(b, cols, 2, '#');
    check_diff_change(&d, row++, a, b,
                      "judge example equal pair shift by 1 detects");

    cols[0] = 12; cols[1] = 44;
    fill_row(a, cols, 2, '#');
    cols[0] = 28; cols[1] = 60;
    fill_row(b, cols, 2, '#');
    check_diff_change(&d, row++, a, b,
                      "equal-char pair translate by 16 detects");

    cols[0] = 8; cols[1] = 56;
    fill_row(a, cols, 2, '#');
    cols[0] = 24; cols[1] = 40;
    fill_row(b, cols, 2, '#');
    check_diff_change(&d, row++, a, b,
                      "symmetric expansion around 32 detects");
    cols[0] = 12; cols[1] = 44;
    fill_row(a, cols, 2, '#');
    cols[0] = 4; cols[1] = 52;
    fill_row(b, cols, 2, '#');
    check_diff_change(&d, row++, a, b,
                      "symmetric expansion around 28 detects");

    cols[0] = 5; cols[1] = 21; cols[2] = 37; cols[3] = 53;
    fill_row(a, cols, 4, '#');
    cols[0] = 6; cols[1] = 22; cols[2] = 38; cols[3] = 54;
    fill_row(b, cols, 4, '#');
    check_diff_change(&d, row++, a, b,
                      "four equal-char period-16 translation detects");

    cols[0] = 10; cols[1] = 26;
    fill_row(a, cols, 2, 'A');
    cols[0] = 11; cols[1] = 27;
    fill_row(b, cols, 2, 'A');
    check_diff_change(&d, row++, a, b,
                      "equal-char 'A' pair translation detects");

    /* Full-row diff parity against exact 81-byte row cache over frames. */
    {
        static char prev[WOZ_ROWS][WOZ_COLS + 1];
        static uint8_t prev_valid[WOZ_ROWS];
        int frame, r, c;

        memset(prev_valid, 0, sizeof prev_valid);
        woz_diff_reset(&d);
        woz_diff_begin(&d, 0, 0);
        for (frame = 0; frame < 12; ++frame) {
            for (r = 0; r < WOZ_ROWS; ++r) {
                char line[WOZ_COLS + 1];
                int want, got;

                for (c = 0; c < WOZ_COLS; ++c) {
                    if ((c + frame * 16 + r * 3) % 29 == 0)
                        line[c] = '#';
                    else if ((c + frame + r) % 17 == 0)
                        line[c] = '*';
                    else
                        line[c] = ' ';
                }
                line[WOZ_COLS] = '\0';
                want = !prev_valid[r] ||
                       memcmp(prev[r], line, WOZ_COLS + 1) != 0;
                got = woz_diff_take(&d, r, line);
                check(got == want,
                      "full-row diff parity vs exact 81-byte row cache");
                if (got) {
                    memcpy(prev[r], line, WOZ_COLS + 1);
                    prev_valid[r] = 1;
                }
            }
            (void)woz_diff_end(&d, WOZ_ROWS);
        }
        /* Identical row beyond the 80-column window suppresses. */
        {
            char la[WOZ_COLS + 8], lb[WOZ_COLS + 8];
            memset(la, 'X', sizeof la);
            memset(lb, 'X', sizeof lb);
            la[WOZ_COLS] = 'A'; lb[WOZ_COLS] = 'B';
            la[WOZ_COLS + 1] = '\0'; lb[WOZ_COLS + 1] = '\0';
            woz_diff_reset(&d);
            woz_diff_begin(&d, 0, 0);
            check(woz_diff_take(&d, 0, la) == 1 &&
                  woz_diff_take(&d, 0, lb) == 0,
                  "80-column truncation suppresses tail-only changes");
        }
    }
}

static void test_signals(void)
{
    check(setup_run(0, 0), "signal setup");
    woz_lores_stop_flag = 0;
    check(!wozcube_lores_stop_requested(), "stop flag clear after init");
    check(raise(SIGINT) == 0, "raise SIGINT");
    check(wozcube_lores_stop_requested(), "SIGINT sets stop flag");
    woz_lores_stop_flag = 0;
    check(raise(SIGTERM) == 0, "raise SIGTERM");
    check(wozcube_lores_stop_requested(), "SIGTERM sets stop flag");
    woz_lores_stop_flag = 0;
    check(raise(SIGHUP) == 0, "raise SIGHUP");
    check(wozcube_lores_stop_requested(), "SIGHUP sets stop flag");
    finish_run();
}

int main(void)
{
    int seen[16];
    int i;

    (void)woz_advance;
    check(woz_lores_is_local_console(0x80u) && woz_lores_is_local_console(0x83u) &&
          !woz_lores_is_local_console(0x85u) && !woz_lores_is_local_console(0x8Du),
          "local-console fd-kind guard (0x80..0x83 vs PTY 0x85..0x8D)");
    memset(seen, 0, sizeof seen);
    test_holes_initialized();
    test_speedup_hud();
    for (i = 0; i < (int)WPU_GEOM_MESH_COUNT; ++i)
        test_mesh(i, seen);
    check(seen[2] > 0, "far edge palette color 2 present (Aux visual + Main)");
    check(seen[14] > 0, "mid edge palette color 14 present");
    check(seen[15] > 0, "near edge/vertex palette color 15 present");
    check(seen[13] > 0, "bright vertex palette color 13 present");
    test_shadow_engine_parity();
    test_shutdown_clears();
    test_lores_fast_backend();
    test_lores_shutdown_and_parity();
    test_diff_cache();
    test_signals();
    if (failures) {
        printf("WOZCUBE_DLORES_HOST FAIL checks=%d failures=%d\n", checks, failures);
        return 1;
    }
    printf("WOZCUBE_DLORES_HOST PASS checks=%d\n", checks);
    return 0;
}

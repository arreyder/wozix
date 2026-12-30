/* wozcube_lores_host_test.c -- HOST/ASan/UBSan suite for A2-4127
 * (`--backend lores` wired into wozcube behind WozGL).
 *
 * Includes the shipped wozcube.c translation unit (renamed main) with the
 * real host WozGL WPU model (WOZCUBE_HOST_WPU=1) so the test exercises the
 * full wozcube -> wozgl -> wozcube_lores -> woz_lores pipeline on the
 * static `woz_lores_host_page[1024]` buffer:
 *  - every mesh CPU vs WPU 40x40 Lo-Res pixels are byte-exact;
 *  - all 64 screen-hole sentinel bytes stay unchanged (0/64);
 *  - all 4 HUD rows are populated with the exact 40-column text;
 *  - SIGINT/SIGTERM/SIGHUP handlers set the stop flag before shutdown
 *    restores the previous handlers.
 *
 * Compile (with ASan/UBSan and the wpu-runtime host sources):
 *   gcc -std=gnu99 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
 *     -fno-sanitize-recover=all -DWOZCUBE_HOST_WPU=1 \
 *     -I apps/maux -I sdk/maux/include -I firmware/wpu-runtime/include \
 *     apps/maux/wozcube_lores_host_test.c \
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

static void decode_hud(const uint8_t *page, int hud_row, char out[41])
{
    const uint8_t *row = page + woz_lores_row_off[20 + hud_row];
    int x;
    for (x = 0; x < 40; ++x)
        out[x] = (char)(row[x] & 0x7Fu);
    out[40] = '\0';
}

static void expect_hud(const uint8_t *page, int hud_row, const char *want,
                       const char *label)
{
    const uint8_t *row = page + woz_lores_row_off[20 + hud_row];
    char got[41];
    char exp[41];
    int i, n = (int)strlen(want);

    decode_hud(page, hud_row, got);
    for (i = 0; i < 40; ++i)
        exp[i] = i < n ? want[i] : ' ';
    exp[40] = '\0';
    check(memcmp(got, exp, 41) == 0, label);
    if (memcmp(got, exp, 41) != 0)
        printf("  HUD row %d got '%s' want '%s'\n", hud_row, got, exp);
    for (i = 0; i < 40; ++i)
        if (!(row[i] & 0x80u)) {
            check(0, "HUD row high-bit text/pad");
            break;
        }
}

static void copy_gfx(const uint8_t *page, uint8_t out[800])
{
    int r;
    for (r = 0; r < 20; ++r)
        memcpy(out + r * 40, page + woz_lores_row_off[r], 40);
}

static int count_nonzero_pixels(const uint8_t *page)
{
    int r, x, n = 0;
    for (r = 0; r < 20; ++r) {
        const uint8_t *row = page + woz_lores_row_off[r];
        for (x = 0; x < 40; ++x) {
            if ((row[x] & 0x0Fu) != 0) n++;
            if ((row[x] >> 4) != 0) n++;
        }
    }
    return n;
}

static void note_palette(const uint8_t *page, int seen[16])
{
    int r, x;
    for (r = 0; r < 20; ++r) {
        const uint8_t *row = page + woz_lores_row_off[r];
        for (x = 0; x < 40; ++x) {
            seen[row[x] & 0x0Fu]++;
            seen[row[x] >> 4]++;
        }
    }
}

static int setup_run(int with_wpu, int mesh)
{
    uint8_t k;

    g_lores = 1;
    g_ascii = 0;
    g_mesh = (uint8_t)mesh;
    g_req_engine = (uint8_t)(with_wpu ? ENG_WPU : ENG_CPU);
    g_wpu_reason = WZW_ABSENT;
    for (k = 0; k < WPU_GEOM_MESH_COUNT; ++k) {
        g_fps[k][0] = 0;
        g_fps[k][1] = 0;
    }
    if (wzInit(&woz_lores_backend, present_cb, "direct-page1") != WZ_OK)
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

static void finish_run(void)
{
    wzw_detach();
    wzShutdown();
}

static void test_holes_initialized(void)
{
    int b, j, n = 0;

    check(setup_run(0, 0), "setup for sentinel page check");
    for (b = 0; b < 8; ++b) {
        for (j = 0; j < 8; ++j) {
            int off = woz_lores_host_hole_offset(b, j);
            if (woz_lores_host_page[off] != woz_lores_host_hole_sentinel(off))
                check(0, "host page hole sentinel initialized");
            n++;
        }
    }
    check(n == 64, "64 host screen-hole sentinels initialized");
    check(woz_lores_host_holes_intact(), "host page holes intact after init");
    check(count_nonzero_pixels(woz_lores_host_page) == 0,
          "host page graphics clear before first frame");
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
    expect_hud(woz_lores_host_page, 1,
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
        uint8_t cpu_gfx[800], wpu_gfx[800];
        char want[96];
        uint32_t frame_no = (uint32_t)(10 + p * 7 + mesh);

        check(setup_run(0, mesh), "CPU setup");
        check(woz_lores_host_holes_intact(), "CPU holes intact after init");
        woz_init(&st);
        st.ax = poses[p][0];
        st.ay = poses[p][1];
        st.az = poses[p][2];
        st.frame = frame_no;
        check(woz_frame(&st, 60u) == WZ_OK, "CPU frame WZ_OK");
        copy_gfx(woz_lores_host_page, cpu_gfx);
        note_palette(woz_lores_host_page, seen);

        snprintf(want, sizeof want, "WOZCUBE LORES %s ENG:CPU", m->name);
        expect_hud(woz_lores_host_page, 0, want, "CPU HUD line 0");
        snprintf(want, sizeof want, "FPS:6.0  SPEEDUP:0.00x  F:%lu",
                 (unsigned long)frame_no);
        expect_hud(woz_lores_host_page, 1, want, "CPU HUD line 1");
        expect_hud(woz_lores_host_page, 2, "WPU:WPU_ABSENT IN:0 OUT:0",
                   "CPU HUD line 2");
        expect_hud(woz_lores_host_page, 3,
                   "[w]CPU/WPU [m]MESH [+/-]SPD [q]QUIT",
                   "CPU HUD line 3");
        check(count_nonzero_pixels(woz_lores_host_page) > 0,
              "CPU frame drew Lo-Res pixels");
        check(wz.st.bytes_in == 0 && wz.st.bytes_out == 0,
              "CPU frame zero WPU bytes");
        check(woz_lores_host_holes_intact(), "CPU frame 0/64 holes");
        finish_run();

        check(setup_run(1, mesh), "WPU setup");
        check(woz_lores_host_holes_intact(), "WPU holes intact after init");
        woz_init(&st);
        st.ax = poses[p][0];
        st.ay = poses[p][1];
        st.az = poses[p][2];
        st.frame = frame_no;
        check(woz_frame(&st, 60u) == WZ_OK, "WPU frame WZ_OK");
        copy_gfx(woz_lores_host_page, wpu_gfx);
        note_palette(woz_lores_host_page, seen);
        check(memcmp(cpu_gfx, wpu_gfx, sizeof cpu_gfx) == 0,
              "CPU == WPU 40x40 Lo-Res pixels exact");
        check(wz.st.bytes_in == 12u && wz.st.bytes_out == (uint32_t)(4u * m->nv),
              "WPU frame byte accounting");
        check(woz_lores_host_holes_intact(), "WPU frame 0/64 holes");

        snprintf(want, sizeof want, "WOZCUBE LORES %s ENG:WPU", m->name);
        expect_hud(woz_lores_host_page, 0, want, "WPU HUD line 0");
        snprintf(want, sizeof want, "FPS:6.0  SPEEDUP:0.00x  F:%lu",
                 (unsigned long)frame_no);
        expect_hud(woz_lores_host_page, 1, want, "WPU HUD line 1");
        snprintf(want, sizeof want, "WPU:OK IN:12 OUT:%lu",
                 (unsigned long)(4u * m->nv));
        expect_hud(woz_lores_host_page, 2, want, "WPU HUD line 2");
        expect_hud(woz_lores_host_page, 3,
                   "[w]CPU/WPU [m]MESH [+/-]SPD [q]QUIT",
                   "WPU HUD line 3");
        finish_run();
    }
}

static void test_shadow_engine_parity(void)
{
    uint8_t ref[1024];
    int r, x;

    check((const uint8_t *)woz_lores_fb == (const uint8_t *)woz_ascii_buf,
          "Lo-Res 800 B shadow aliases woz_ascii_buf union (0 extra BSS)");
    check(sizeof woz_lores_fb == 800u, "shadow framebuffer is 800 bytes");
    check(setup_run(0, 0), "parity setup");
    memset(ref, 0, sizeof ref);
    woz_lores_clear(ref, 0);
    woz_lores_line(ref, 0, 0, 39, 39, 15);
    woz_lores_line(ref, 39, 0, 0, 39, 14);
    woz_lores_line(ref, 5, 5, 30, 15, 2);
    woz_lores_line(ref, 12, 34, 0, 0, 14);
    woz_lores_plot(ref, 12, 34, 15);
    woz_lores_plot(ref, 7, 39, 13);
    woz_lores_plot(ref, 39, 39, 15);
    wozcube_lores_begin();
    wozcube_lores_draw_edge(0, 0, 39, 39, 2);
    wozcube_lores_draw_edge(39, 0, 0, 39, 1);
    wozcube_lores_draw_edge(5, 5, 30, 15, 0);
    wozcube_lores_draw_edge(12, 34, 0, 0, 1);
    wozcube_lores_draw_vertex(12, 34, 2);
    wozcube_lores_draw_vertex(7, 39, 1);
    wozcube_lores_draw_vertex(39, 39, 2);
    wozcube_lores_end();
    for (r = 0; r < 20; ++r)
        for (x = 0; x < 40; ++x)
            check(woz_lores_host_page[woz_lores_row_off[r] + x] ==
                  ref[woz_lores_row_off[r] + x],
                  "8-bit shadow edge/vertex pixel parity with engine");
    check(woz_lores_host_holes_intact(), "shadow parity preserves 64 holes");
    finish_run();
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

    memset(seen, 0, sizeof seen);
    test_holes_initialized();
    test_speedup_hud();
    for (i = 0; i < (int)WPU_GEOM_MESH_COUNT; ++i)
        test_mesh(i, seen);
    check(seen[2] > 0, "far edge palette color 2 present");
    check(seen[14] > 0, "mid edge palette color 14 present");
    check(seen[15] > 0, "near edge/vertex palette color 15 present");
    check(seen[13] > 0, "bright vertex palette color 13 present");
    check(seen[0] > 0, "black cleared background present");
    test_shadow_engine_parity();
    test_signals();
    if (failures) {
        printf("WOZCUBE_LORES_HOST FAIL checks=%d failures=%d\n", checks, failures);
        return 1;
    }
    printf("WOZCUBE_LORES_HOST PASS checks=%d\n", checks);
    return 0;
}

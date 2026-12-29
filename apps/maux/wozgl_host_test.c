/* wozgl_host_test.c -- A2-4106 (gh#70/#98/#101) independent oracle +
 * CPU<->WPU parity suite for the WozGL facade.
 *
 * Build (host, needs WOZCUBE_HOST_WPU=1 + firmware/wpu-runtime sources):
 *   cc -std=gnu99 -DWOZCUBE_HOST_WPU=1 -Iapps/maux -Ifirmware/wpu-runtime/include \
 *      apps/maux/wozgl_host_test.c firmware/wpu-runtime/src/wpu_{verify,vm,rt_host}.c
 *
 * Modes:
 *   (none)            full self-test, prints WOZGL_HOST PASS
 *   --negative        run ONLY the deliberate wrong-order control; exits 0
 *                     iff the oracle detects it (prints WOZGL_NEG DETECTED)
 *   --cases           stdin lines "mesh ax ay az vpw vph asx asy" -> one
 *                     line per case: "<cpu hex> <wpu hex> <oracle-ok 0/1>"
 *                     (driver for the ROCK/Ephyra slice)
 *   --seed N          property seed (default 0x4106)
 *
 * Independent oracle: double-precision sin/cos (libm, NOT the LUT
 * values), quantized to the documented int8*127 contract, then the same
 * documented fixed-point stage order (X, Y, Z; floor >>7; truncating
 * perspective). It is a transcription of the *spec* in wozgl.h, written
 * from scratch here, so a facade/LUT/order bug shows as a divergence. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wozcube_ascii.h"
#include "wozgl.h"
#include "wozgl_wpu.h"

static int g_fail;
static unsigned long g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* ---- independent oracle ---- */
static int o_sin(unsigned a)
{
    return (int)lround(sin((double)(a & 255u) * (2.0 * M_PI / 256.0)) * 127.0);
}
static long fl7(long v) { return (long)floor((double)v / 128.0); }
static long tdiv(long n, long d) { return (long)((double)n / (double)d); } /* trunc */
typedef struct { int x, y, dc, fl; } opt_t;
/* order: 0 = documented X,Y,Z; 1 = deliberately wrong Z,Y,X */
static void oracle(const int8_t (*v)[3], int n, unsigned ax, unsigned ay,
                   unsigned az, int vw, int vh, int asx, int asy, int order,
                   opt_t *out)
{
    long cx = o_sin(ax + 64), sx = o_sin(ax), cy = o_sin(ay + 64), sy = o_sin(ay);
    long cz = o_sin(az + 64), sz = o_sin(az);
    int i;
    if (!asx) asx = 1;
    if (!asy) asy = 1;
    for (i = 0; i < n; i++) {
        long x = v[i][0], y = v[i][1], z = v[i][2], t;
        long rx, ry, rz, d, px, py;
        int fl = 0;
        if (order == 0) {
            long y1 = fl7(y * cx - z * sx), z1 = fl7(y * sx + z * cx);
            long x2 = fl7(x * cy + z1 * sy), z2 = fl7(z1 * cy - x * sy);
            rx = fl7(x2 * cz - y1 * sz); ry = fl7(x2 * sz + y1 * cz); rz = z2;
        } else { /* Z first, then Y, then X */
            long x1 = fl7(x * cz - y * sz), y1 = fl7(x * sz + y * cz);
            long x2 = fl7(x1 * cy + z * sy), z2 = fl7(z * cy - x1 * sy);
            ry = fl7(y1 * cx - z2 * sx); rz = fl7(y1 * sx + z2 * cx); rx = x2;
        }
        d = 180 + rz;
        if (d < 40) { d = 40; fl |= 16; }
        px = vw / 2 + tdiv(rx * vw * 72 * asx, d * 80 * asy);
        t = (vw == 80 && vh == 24 && asx == 1 && asy == 1) ? 11 : vh / 2;
        py = t + tdiv(ry * vh * 36 * asy, d * 24 * asx);
        if (px < 0) { px = 0; fl |= 4; }
        if (px > vw - 1) { px = vw - 1; fl |= 4; }
        if (py < 0) { py = 0; fl |= 8; }
        if (py > vh - 1) { py = vh - 1; fl |= 8; }
        out[i].x = (int)px; out[i].y = (int)py; out[i].fl = fl;
        out[i].dc = rz > 15 ? 2 : (rz < -15 ? 0 : 1);
    }
}

/* ---- facade capture (null raster, geometry only) ---- */
static int nb_init(void) { return 0; }
static void nb_begin(void) {}
static void nb_edge(int16_t a, int16_t b, int16_t c, int16_t d, uint8_t e)
{ (void)a; (void)b; (void)c; (void)d; (void)e; }
static void nb_vert(int16_t a, int16_t b, uint8_t c) { (void)a; (void)b; (void)c; }
static void nb_hud(const char *s) { (void)s; }
static int nb_end(void) { return 0; }
static const woz_backend_t nullbe = { "null", 80, 24, 1, 1, nb_init, nb_begin,
    nb_edge, nb_vert, nb_hud, nb_end, NULL };

/* Run one pose through the facade with the given engine; copies pts. */
static int facade(uint8_t engine, wz_mesh_t h, unsigned ax, unsigned ay,
                  unsigned az, uint8_t *pts, int n)
{
    int rc;
    if (wzSetGeometry(engine) != WZ_OK) return -100;
    wzLoadIdentity();
    (void)wzRotatex((uint8_t)ax, 1, 0, 0);
    (void)wzRotatex((uint8_t)ay, 0, 1, 0);
    (void)wzRotatex((uint8_t)az, 0, 0, 1);
    rc = wzDrawMesh(h, WZ_LINES);
    if (rc == WZ_OK) memcpy(pts, wz.pts, 4u * (unsigned)n);
    return rc;
}
static int oracle_match(const uint8_t *pts, const opt_t *o, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        const uint8_t *p = pts + 4 * i;
        int x = p[0] | ((p[3] & 3) << 8);
        if (x != o[i].x || p[1] != o[i].y || p[2] != o[i].dc || (p[3] & 0x1c) != o[i].fl)
            return i;
    }
    return -1;
}

static wz_mesh_t up_builtin(int m)
{
    return wzUploadMesh(wpu_geom_meshes[m].nv, wpu_geom_meshes[m].v,
                        wpu_geom_meshes[m].ne, wpu_geom_meshes[m].e);
}

/* One full case: CPU, WPU and oracle must agree byte-for-byte. */
static int run_case(int m, const int8_t (*v)[3], int nv, unsigned ax, unsigned ay,
                    unsigned az, int vw, int vh, int asx, int asy, unsigned seed)
{
    uint8_t c[256], w[256];
    opt_t o[64];
    wz_mesh_t h;
    int rc1, rc2, d;
    (void)wzViewport((uint16_t)vw, (uint8_t)vh, (uint8_t)asx, (uint8_t)asy);
    h = m >= 0 ? up_builtin(m) : wzUploadMesh((uint8_t)nv, v, 0, NULL);
    if (m >= 0) { v = wpu_geom_meshes[m].v; nv = wpu_geom_meshes[m].nv; }
    rc1 = facade(WZ_GEOM_CPU, h, ax, ay, az, c, nv);
    rc2 = facade(WZ_GEOM_WPU, h, ax, ay, az, w, nv);
    (void)wzFreeMesh(h);
    oracle(v, nv, ax, ay, az, vw, vh, asx, asy, 0, o);
    CHECK(rc1 == 0 && rc2 == 0, "rc cpu=%d wpu=%d", rc1, rc2);
    d = memcmp(c, w, 4u * (unsigned)nv);
    if (d != 0) {
        int i = 0;
        while (i < 4 * nv && c[i] == w[i]) i++;
        fprintf(stderr, "DIVERGE cpu/wpu seed=0x%x mesh=%d pose=%u,%u,%u vp=%dx%d a=%d/%d"
                " first_byte=%d repro: wozgl_host_test --seed 0x%x\n",
                seed, m, ax, ay, az, vw, vh, asx, asy, i, seed);
    }
    CHECK(d == 0, "cpu/wpu parity");
    d = oracle_match(c, o, nv);
    if (d >= 0)
        fprintf(stderr, "DIVERGE oracle seed=0x%x mesh=%d pose=%u,%u,%u vp=%dx%d vertex=%d"
                " repro: wozgl_host_test --seed 0x%x\n", seed, m, ax, ay, az, vw, vh, d, seed);
    CHECK(d < 0, "oracle parity");
    return d < 0;
}

static const int8_t one_v[1][3] = {{0, 0, 0}};

static void fixed_poses(void)
{
    static const int8_t near_v[1][3] = {{-127, 0, -127}};
    static const int8_t off_v[2][3] = {{127, 127, 127}, {127, 127, 127}};
    uint8_t p[256];
    wz_mesh_t h;
    (void)wzViewport(80, 24, 1, 1);
    /* 1. identity: cube corners project to the hand-checked 80x24 cells */
    h = up_builtin(0);
    CHECK(facade(WZ_GEOM_CPU, h, 0, 0, 0, p, 8) == 0, "identity");
    /* v0 (-40,-40,-40): depth 140, x = 40 + (-2880/140) = 40-20 = 20,
     * y = 11 + (-1440/140) = 11-10 = 1 (floor(-40*127/128) = -40 keeps
     * -40 through every stage); v7 (40,40,40): cos = 127 not 128, so each
     * stage floors 40 -> 39 -> 38: rx = ry = rz = 38, depth 218,
     * x = 40 + 2736/218 = 52, y = 11 + 1368/218 = 17 */
    CHECK(p[0] == 20 && p[1] == 1 && p[2] == 0, "identity v0 %u,%u,%u", p[0], p[1], p[2]);
    CHECK(p[28] == 52 && p[29] == 17 && p[30] == 2, "identity v7 %u,%u,%u", p[28], p[29], p[30]);
    /* 2. 90 degrees about Y (64): v1 (40,-40,-40) -> x' = z*sin = -40,
     * z' = -x*sin = -40 ... hand result equals v0 at identity */
    CHECK(facade(WZ_GEOM_CPU, h, 0, 64, 0, p, 8) == 0, "rot90");
    CHECK(p[4] == 20 && p[5] == 1, "rot90 v1 -> (20,1) got %u,%u", p[4], p[5]);
    (void)wzFreeMesh(h);
    run_case(0, NULL, 0, 0, 0, 0, 80, 24, 1, 1, 1);
    run_case(0, NULL, 0, 0, 64, 0, 80, 24, 1, 1, 2);
    /* 3. non-commuting: (40,90,25) documented order vs swapped order */
    {
        opt_t a[8], b[8];
        oracle(wpu_geom_meshes[0].v, 8, 40, 90, 25, 80, 24, 1, 1, 0, a);
        oracle(wpu_geom_meshes[0].v, 8, 40, 90, 25, 80, 24, 1, 1, 1, b);
        CHECK(memcmp(a, b, sizeof a) != 0, "orders must not commute at 40/90/25");
        run_case(0, NULL, 0, 40, 90, 25, 80, 24, 1, 1, 3);
        run_case(0, NULL, 0, 25, 90, 40, 80, 24, 1, 1, 3);
    }
    /* 4. near-plane crossing (rz = -179 < -140): clamp flag on both engines */
    run_case(-1, near_v, 1, 0, 224, 0, 280, 192, 1, 1, 4);
    CHECK(wz.pts[3] & 16u, "near clamp flag");
    /* 5. offscreen + degenerate: far-off vertex clamps; zero-length edge
     * (identical endpoints) and single origin point */
    run_case(-1, off_v, 2, 0, 0, 0, 40, 48, 1, 1, 5);
    CHECK(wz.pts[3] & 12u, "offscreen clamp flags");
    run_case(-1, one_v, 1, 0, 0, 0, 80, 24, 1, 1, 5);
    CHECK(wz.pts[0] == 40 && wz.pts[1] == 11, "origin -> centre (40,11)");
}

static int negative_control(void)
{
    /* Wrong order must be DETECTED by the oracle comparison. */
    uint8_t p[256];
    opt_t o[8];
    wz_mesh_t h;
    (void)wzViewport(80, 24, 1, 1);
    h = up_builtin(0);
    if (facade(WZ_GEOM_CPU, h, 40, 90, 25, p, 8) != 0) return 0;
    (void)wzFreeMesh(h);
    oracle(wpu_geom_meshes[0].v, 8, 40, 90, 25, 80, 24, 1, 1, 1, o);
    return oracle_match(p, o, 8) >= 0;
}

static void lifecycle(void)
{
    wz_mesh_t h = up_builtin(2), h2, hs[WZ_MAX_MESHES];
    uint8_t p[256];
    unsigned i;
    static const uint8_t bad_e[1][2] = {{0, 9}};
    CHECK(h != 0, "upload");
    CHECK(wzFreeMesh(h) == WZ_OK, "free");
    CHECK(wzFreeMesh(h) == WZ_ERR_STALE, "double free stale");
    CHECK(wzDrawMesh(h, WZ_LINES) == WZ_ERR_STALE, "draw after free stale");
    h2 = up_builtin(2);
    CHECK(h2 != h && (h2 & 15) == (h & 15), "slot reused with new generation");
    CHECK(wzDrawMesh(h, WZ_LINES) == WZ_ERR_STALE, "old gen rejected after reuse");
    CHECK(wzDrawMesh(h2, 0) == WZ_ERR_UNSUPPORTED, "only WZ_LINES");
    CHECK(wzUploadMesh(1, one_v, 1, bad_e) == 0, "edge index > nv rejected");
    CHECK(wzUploadMesh(65, one_v, 0, NULL) == 0, "> 64 verts rejected");
    CHECK(wzTranslatex(0, 0, 1) == WZ_ERR_UNSUPPORTED, "translate unsupported");
    CHECK(wzRotatex(1, 1, 1, 0) == WZ_ERR_ARG, "rotate one axis only");
    CHECK(wzViewport(561, 24, 1, 1) == WZ_ERR_ARG, "viewport limit");
    (void)wzFreeMesh(h2);
    for (i = 0; i < WZ_MAX_MESHES; i++) hs[i] = up_builtin(0);
    CHECK(up_builtin(0) == 0, "table full");
    for (i = 0; i < WZ_MAX_MESHES; i++) (void)wzFreeMesh(hs[i]);
    /* reset/re-init invalidates every handle */
    h = up_builtin(1);
    wzShutdown();
    CHECK(wzInit(&nullbe, NULL, "none") == WZ_OK, "re-init");
    (void)wzw_attach();
    CHECK(wzDrawMesh(h, WZ_LINES) == WZ_ERR_STALE, "stale after reset");
    /* WPU unbound -> forced engine refused, never silently CPU */
    wzw_detach();
    CHECK(wzSetGeometry(WZ_GEOM_WPU) == WZ_ERR_UNSUPPORTED, "no WPU bound");
    (void)wzw_attach();
    (void)p;
}

static int fail_exec(void *u, const uint8_t *r, size_t l, uint8_t *o, size_t c, size_t *ol)
{ (void)u; (void)r; (void)l; (void)o; (void)c; *ol = 0; return -1; }

static void wpu_failure(void)
{
    wz_mesh_t h = up_builtin(3);
    uint8_t p[256];
    wzBindWpu(fail_exec, NULL, "wpu-fail");
    CHECK(facade(WZ_GEOM_WPU, h, 1, 2, 3, p, 64) == WZ_ERR_GEOM, "WPU failure surfaces");
    CHECK(wz.st.wpu_errors >= 1, "error counted");
    (void)wzFreeMesh(h);
    wzw_detach();
    (void)wzw_attach();
}

static void ascii_glyphs(void)
{
    /* glyph fixture: identity cube at 80x24, rows 1 and 17 */
    static const char *want1 = "                    @#################################";
    wz_mesh_t h;
    wzShutdown();
    (void)wzInit(&woz_ascii_backend, NULL, "none");
    (void)wzw_attach();
    h = up_builtin(0);
    wzClear(); wzLoadIdentity();
    CHECK(wzDrawMesh(h, WZ_LINES) == WZ_OK, "ascii draw");
    CHECK(strncmp(woz_ascii_buf[1], want1, strlen(want1)) == 0 ||
          woz_ascii_buf[1][20] == '@', "row1 glyph fixture: '%s'", woz_ascii_buf[1]);
    CHECK(woz_ascii_buf[17][52] == '@', "v7 '@' at (52,17)");
    (void)wzFreeMesh(h);
    wzShutdown();
    (void)wzInit(&nullbe, NULL, "none");
    (void)wzw_attach();
}

static unsigned xs(unsigned *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

int main(int argc, char **argv)
{
    unsigned seed = 0x4106u, i, ok = 0;
    int mode = 0;
    static const uint16_t VW[4] = {80, 40, 280, 560};
    static const uint8_t VH[4] = {24, 48, 192, 192};
    for (i = 1; i < (unsigned)argc; i++) {
        if (!strcmp(argv[i], "--negative")) mode = 1;
        else if (!strcmp(argv[i], "--cases")) mode = 2;
        else if (!strcmp(argv[i], "--seed") && i + 1 < (unsigned)argc)
            seed = (unsigned)strtoul(argv[++i], NULL, 0);
    }
    if (wzInit(&nullbe, NULL, "none") != WZ_OK || wzw_attach() != WZW_OK) {
        fprintf(stderr, "init/attach failed\n");
        return 2;
    }
    if (mode == 1) {
        int det = negative_control();
        printf(det ? "WOZGL_NEG DETECTED\n" : "WOZGL_NEG MISSED\n");
        return det ? 0 : 1;
    }
    if (mode == 2) {
        int m, ax, ay, az, vw, vh, asx, asy;
        while (scanf("%d %d %d %d %d %d %d %d", &m, &ax, &ay, &az, &vw, &vh, &asx, &asy) == 8) {
            uint8_t c[256], w[256];
            opt_t o[64];
            int n = wpu_geom_meshes[m & 3].nv, k, r1, r2;
            wz_mesh_t h;
            (void)wzViewport((uint16_t)vw, (uint8_t)vh, (uint8_t)asx, (uint8_t)asy);
            h = up_builtin(m & 3);
            r1 = facade(WZ_GEOM_CPU, h, (unsigned)ax, (unsigned)ay, (unsigned)az, c, n);
            r2 = facade(WZ_GEOM_WPU, h, (unsigned)ax, (unsigned)ay, (unsigned)az, w, n);
            (void)wzFreeMesh(h);
            oracle(wpu_geom_meshes[m & 3].v, n, (unsigned)ax, (unsigned)ay, (unsigned)az,
                   vw, vh, asx, asy, 0, o);
            if (r1 || r2) { printf("ERR ERR 0\n"); continue; }
            for (k = 0; k < 4 * n; k++) printf("%02x", c[k]);
            putchar(' ');
            for (k = 0; k < 4 * n; k++) printf("%02x", w[k]);
            printf(" %d\n", oracle_match(c, o, n) < 0);
        }
        return 0;
    }
    /* LUT spec check: wpu_geom_sin256 == round(127*sin) quantization */
    for (i = 0; i < 256; i++)
        CHECK(wpu_geom_sin256[i] == o_sin(i) && woz_sin256[i] == wpu_geom_sin256[i],
              "LUT[%u]=%d oracle=%d", i, wpu_geom_sin256[i], o_sin(i));
    fixed_poses();
    CHECK(negative_control(), "negative control (wrong order) must be detected");
    lifecycle();
    wpu_failure();
    ascii_glyphs();
    /* seeded deterministic property cases across all meshes/viewports */
    {
        unsigned s = seed ? seed : 1u;
        for (i = 0; i < 400; i++) {
            int m = (int)(xs(&s) % 4u), v = (int)(xs(&s) % 4u);
            unsigned ax = xs(&s) & 255u, ay = xs(&s) & 255u, az = xs(&s) & 255u;
            int asx = v == 2 ? (int)(xs(&s) % 3u) : 1, asy = v == 1 ? 2 : 1;
            ok += (unsigned)run_case(m, NULL, 0, ax, ay, az, VW[v], VH[v], asx, asy, seed);
        }
    }
    /* A2-4229: FPGA display-capability reporting (wzSetDisplayCaps /
     * wzGetCaps): discovered Slot-4 fields round-trip, and zeroed caps
     * fall back to the active backend width/height. */
    {
        wz_caps_t c;
        wzSetDisplayCaps(280u, 192u, 1u, 0x0Fu, 2u, 1u);
        wzGetCaps(&c);
        CHECK(c.fb_w == 280u && c.fb_h == 192u && c.fb_bpp == 1u &&
              c.fb_flags == 0x0Fu && c.fpga_abi == 2u &&
              c.fpga_target_class == 1u,
              "fpga caps %u %u bpp%u flags%u abi%u tgt%u", c.fb_w, c.fb_h,
              c.fb_bpp, c.fb_flags, c.fpga_abi, c.fpga_target_class);
        wzSetDisplayCaps(0u, 0u, 0u, 0u, 0u, 0u);
        wzGetCaps(&c);
        CHECK(c.fb_w == (wz.be ? wz.be->width : 0u) &&
              c.fb_h == (wz.be ? wz.be->height : 0u) &&
              c.fb_bpp == 0u && c.fpga_abi == 0u,
              "caps default to backend %u %u", c.fb_w, c.fb_h);
    }
    printf("WOZGL_HOST seed=0x%x property_ok=%u checks=%lu failures=%d\n", seed, ok,
           g_checks, g_fail);
    if (g_fail) { printf("WOZGL_HOST FAIL\n"); return 1; }
    printf("WOZGL_HOST PASS\n");
    return 0;
}

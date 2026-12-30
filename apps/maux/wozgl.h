/* wozgl.h -- minimal private fixed-point WozGL facade (A2-4106, gh#70).
 *
 * Strictly the call set wozcube uses. Header-only, zero allocation,
 * single context, 65C02 (LLVM-MOS) + host C99.
 *
 * Numeric contract (identical on the CPU and WPU geometry providers):
 *  - Vertices: int8 object-space x,y,z (|v| <= 127; built-in meshes <= 40).
 *  - Angles: uint8, 256 steps = full turn; sin LUT int8 scaled by 127
 *    (wpu_geom_sin256 == wozcube_geom.h woz_sin256).
 *  - Transform order is FIXED: rotate about X, then Y, then Z, each stage
 *    `(a*c -/+ b*s) >> 7` (arithmetic shift = floor). wzRotatex() calls
 *    accumulate the angle of their axis; call order does not change the
 *    composition (documented limitation; there is no general matrix stack).
 *  - Projection: depth = 180 + rz, near-plane clamp depth >= 40 (flag b4);
 *    sx = vp_w/2 + trunc(rx*vp_w*72*asx / (depth*80*asy)),
 *    sy = vp_h/2 + trunc(ry*vp_h*36*asy / (depth*24*asx)), except the
 *    legacy 80x24 1:1 path which centres y at 11. Points are clamped into
 *    the viewport (flags b2/b3); depth class 2 near (rz>15), 0 far
 *    (rz<-15), else 1.
 *  - Limits: <= 64 vertices, <= 128 edges per mesh, viewport <= 560x192,
 *    aspect 1..16.
 *  - wzTranslatex: only (0,0,0) is supported (the WPU module has no
 *    translation term); anything else returns WZ_ERR_UNSUPPORTED.
 *
 * Resources: wzUploadMesh() returns a handle = (generation << 4) | slot.
 * The caller keeps vertex/edge arrays alive until wzFreeMesh(). Built-in
 * meshes (wpu_geom_meshes[] pointers) are sent to the WPU as a 12-byte
 * request (mesh resident in the module image); any other mesh is sent
 * inline every draw (12 + 3N bytes: the runtime zeroes the arena per EXEC,
 * persistent device handles are gh#102). Freed handles, and every handle
 * after wzShutdown()/re-init, are rejected (WZ_ERR_STALE).
 *
 * Providers are reported separately: geometry (cpu / wpu-rt / wpu-vm),
 * raster (ascii / lores / dlores / fpga), present (ansi-diff / plain-rows /
 * direct-page1 / swap-vblank). Display backends publish framebuffer
 * capability fields (fb_w, fb_h, fb_bpp, fb_flags, fpga_abi,
 * fpga_target_class) via wzSetDisplayCaps(); for non-FPGA backends the
 * framebuffer dimensions default to the backend width/height.
 *
 * Tests: apps/maux/wozgl_host_test.c (independent double-precision oracle,
 * CPU == WPU parity on the real wpu_rt_host + 0xA2C3 module), driven by
 * scripts/host-tests.d/test-a2-A2-4106-wozgl.py and the ROCK crate test
 * tests/ephyra/tests/wozgl_geom_parity.rs. ASCII output is checked against
 * glyph fixtures only. An opt-in software GLES 1.1 pixel probe (a development
 * host has libGLESv1_CM 1.0 + libEGL_mesa 1.5) may compare rendered *scenes*
 * later; it is never an ASCII oracle and never a fast-CI dependency.
 */
#ifndef WOZGL_H
#define WOZGL_H
#include <stddef.h>
#include <stdint.h>

#include "wozcube_geom.h"
/* Shared CPU/WPU geometry ABI (read-only, firmware/wpu-runtime). */
#include "../../firmware/wpu-runtime/include/wpu_geom_ref.h"

enum {
    WZ_OK = 0,
    WZ_ERR_ARG = -1,
    WZ_ERR_STALE = -2,
    WZ_ERR_FULL = -3,
    WZ_ERR_UNSUPPORTED = -4,
    WZ_ERR_GEOM = -5,   /* WPU geometry provider failed (no silent CPU) */
    WZ_ERR_STATE = -6
};
enum { WZ_GEOM_CPU = 0, WZ_GEOM_WPU = 1 };
enum { WZ_LINES = 1 };
#define WZ_MAX_MESHES 8u
#define WZ_MAX_VERTS WPU_GEOM_MAX_VERTS
#define WZ_MAX_EDGES 128u

typedef uint16_t wz_mesh_t;

/* WPU geometry transport: run one geometry request (wpu_geom_ref.h ABI);
 * 0 on success with *out_len response bytes. */
typedef int (*wz_geom_exec_fn)(void *user, const uint8_t *req, size_t len,
                               uint8_t *out, size_t cap, size_t *out_len);
typedef void (*wz_present_fn)(void);

typedef struct {
    const char *geom;     /* active geometry provider */
    const char *raster;   /* "ascii" / "lores" / "dlores" / "fpga" */
    const char *present;  /* "ansi-diff" / "plain-rows" / "swap-vblank" */
    uint8_t wpu_bound;
    uint8_t max_verts;
    uint8_t max_edges;
    uint16_t fb_w;        /* display framebuffer geometry (discovered) */
    uint16_t fb_h;
    uint8_t fb_bpp;
    uint8_t fb_flags;
    uint8_t fpga_abi;
    uint8_t fpga_target_class;
} wz_caps_t;

typedef struct {
    uint32_t draws, wpu_calls, wpu_errors;
    uint32_t bytes_in, bytes_out;     /* WPU request/response bytes */
    uint32_t upload_inline_bytes;     /* re-sent inline vertex bytes */
    int last_err;
} wz_stats_t;

typedef struct {
    uint8_t used, gen, builtin, nv, ne;
    const int8_t (*v)[3];
    const uint8_t (*e)[2];
} wz_slot_t;

static struct {
    uint8_t inited, engine, gen_base;
    uint16_t vpw;
    uint8_t vph, asx, asy, ax, ay, az, r, g, b;
    const woz_backend_t *be;
    wz_present_fn present;
    const char *present_name;
    wz_geom_exec_fn wpu;
    void *wpu_user;
    const char *wpu_name;
    wz_slot_t mesh[WZ_MAX_MESHES];
    uint8_t req[WPU_GEOM_REQ_BYTES + 3u * WPU_GEOM_MAX_VERTS];
    uint8_t pts[4u * WPU_GEOM_MAX_VERTS];
    uint16_t fb_w, fb_h;
    uint8_t fb_bpp, fb_flags, fpga_abi, fpga_target_class;
    wz_stats_t st;
} wz;

static WPU_GEOM_UNUSED void wzSetDisplayCaps(uint16_t fb_w, uint16_t fb_h,
                                             uint8_t fb_bpp, uint8_t fb_flags,
                                             uint8_t fpga_abi,
                                             uint8_t fpga_target_class)
{
    wz.fb_w = fb_w; wz.fb_h = fb_h;
    wz.fb_bpp = fb_bpp; wz.fb_flags = fb_flags;
    wz.fpga_abi = fpga_abi; wz.fpga_target_class = fpga_target_class;
}

static WPU_GEOM_UNUSED int wzInit(const woz_backend_t *be, wz_present_fn present,
                                  const char *present_name)
{
    uint8_t g = (uint8_t)(wz.gen_base + 1u); /* bumps every init: stale guard */
    uint8_t i;
    if (be == NULL) return WZ_ERR_ARG;
    for (i = 0; i < WZ_MAX_MESHES; i++) { wz.mesh[i].used = 0; wz.mesh[i].gen = 0; }
    wz.gen_base = g;
    wz.be = be; wz.present = present; wz.present_name = present_name;
    wz.engine = WZ_GEOM_CPU;
    wz.vpw = be->width; wz.vph = (uint8_t)be->height;
    wz.asx = be->aspect_x; wz.asy = be->aspect_y;
    wz.ax = wz.ay = wz.az = 0; wz.r = wz.g = wz.b = 255;
    wz.st.draws = wz.st.wpu_calls = wz.st.wpu_errors = 0;
    wz.st.bytes_in = wz.st.bytes_out = wz.st.upload_inline_bytes = 0;
    wz.st.last_err = 0;
    wz.fb_w = wz.fb_h = 0;
    wz.fb_bpp = wz.fb_flags = wz.fpga_abi = wz.fpga_target_class = 0;
    if (be->init() != 0) return WZ_ERR_STATE;
    wz.inited = 1;
    return WZ_OK;
}
static WPU_GEOM_UNUSED void wzBindWpu(wz_geom_exec_fn fn, void *user, const char *name)
{
    wz.wpu = fn; wz.wpu_user = user; wz.wpu_name = name;
    if (fn == NULL && wz.engine == WZ_GEOM_WPU) wz.engine = WZ_GEOM_CPU;
}
static WPU_GEOM_UNUSED int wzSetGeometry(uint8_t engine)
{
    if (engine == WZ_GEOM_WPU && wz.wpu == NULL) return WZ_ERR_UNSUPPORTED;
    if (engine > WZ_GEOM_WPU) return WZ_ERR_ARG;
    wz.engine = engine;
    return WZ_OK;
}
static WPU_GEOM_UNUSED void wzGetCaps(wz_caps_t *c)
{
    c->geom = wz.engine == WZ_GEOM_WPU ? wz.wpu_name : "cpu";
    c->raster = wz.be ? wz.be->name : "none";
    c->present = wz.present_name ? wz.present_name : "none";
    c->wpu_bound = wz.wpu != NULL;
    c->max_verts = (uint8_t)WZ_MAX_VERTS;
    c->max_edges = (uint8_t)WZ_MAX_EDGES;
    c->fb_w = wz.fb_w ? wz.fb_w : (wz.be ? wz.be->width : 0);
    c->fb_h = wz.fb_h ? wz.fb_h : (wz.be ? wz.be->height : 0);
    c->fb_bpp = wz.fb_bpp;
    c->fb_flags = wz.fb_flags;
    c->fpga_abi = wz.fpga_abi;
    c->fpga_target_class = wz.fpga_target_class;
}
static WPU_GEOM_UNUSED int wzViewport(uint16_t w, uint8_t h, uint8_t asx, uint8_t asy)
{
    if (w == 0 || w > WPU_GEOM_MAX_VPW || h == 0 || h > WPU_GEOM_MAX_VPH ||
        asx > WPU_GEOM_MAX_ASPECT || asy > WPU_GEOM_MAX_ASPECT)
        return WZ_ERR_ARG;
    wz.vpw = w; wz.vph = h; wz.asx = asx; wz.asy = asy;
    return WZ_OK;
}
static WPU_GEOM_UNUSED wz_mesh_t wzUploadMesh(uint8_t nv, const int8_t (*v)[3],
                                              uint8_t ne, const uint8_t (*e)[2])
{
    uint8_t i, k;
    if (!wz.inited || nv == 0 || nv > WZ_MAX_VERTS || ne > WZ_MAX_EDGES ||
        v == NULL || (ne && e == NULL))
        return 0;
    for (k = 0; k < ne; k++)
        if (e[k][0] >= nv || e[k][1] >= nv) return 0;
    for (i = 0; i < WZ_MAX_MESHES; i++) {
        wz_slot_t *s = &wz.mesh[i];
        if (s->used) continue;
        s->used = 1; s->nv = nv; s->ne = ne; s->v = v; s->e = e;
        s->builtin = 0xFF;
        for (k = 0; k < WPU_GEOM_MESH_COUNT; k++)
            if (wpu_geom_meshes[k].v == v && wpu_geom_meshes[k].nv == nv)
                s->builtin = k;
        s->gen = (uint8_t)((wz.gen_base << 4) | ((s->gen + 1u) & 0x0Fu));
        if (s->gen == 0) s->gen = 1;
        return (wz_mesh_t)(((uint16_t)s->gen << 4) | i);
    }
    wz.st.last_err = WZ_ERR_FULL;
    return 0;
}
static wz_slot_t *wz_lookup(wz_mesh_t h)
{
    uint8_t i = (uint8_t)(h & 0x0Fu);
    if (!wz.inited || h == 0 || i >= WZ_MAX_MESHES) return NULL;
    if (!wz.mesh[i].used || wz.mesh[i].gen != (uint8_t)(h >> 4)) return NULL;
    return &wz.mesh[i];
}
static WPU_GEOM_UNUSED int wzFreeMesh(wz_mesh_t h)
{
    wz_slot_t *s = wz_lookup(h);
    if (s == NULL) return WZ_ERR_STALE;
    s->used = 0;
    return WZ_OK;
}
static WPU_GEOM_UNUSED void wzClear(void) { if (wz.be) wz.be->begin_frame(); }
static WPU_GEOM_UNUSED void wzLoadIdentity(void) { wz.ax = wz.ay = wz.az = 0; }
static WPU_GEOM_UNUSED int wzTranslatex(int8_t x, int8_t y, int8_t z)
{
    return (x | y | z) ? WZ_ERR_UNSUPPORTED : WZ_OK;
}
/* GL-style rotatex(angle, x, y, z): exactly one axis selector nonzero. */
static WPU_GEOM_UNUSED int wzRotatex(uint8_t angle, uint8_t x, uint8_t y, uint8_t z)
{
    if ((x != 0) + (y != 0) + (z != 0) != 1) return WZ_ERR_ARG;
    if (x) wz.ax = (uint8_t)(wz.ax + angle);
    else if (y) wz.ay = (uint8_t)(wz.ay + angle);
    else wz.az = (uint8_t)(wz.az + angle);
    return WZ_OK;
}
static WPU_GEOM_UNUSED void wzColor3ub(uint8_t r, uint8_t g, uint8_t b)
{
    wz.r = r; wz.g = g; wz.b = b; /* ascii raster: depth class picks glyph */
}
/* Geometry only: fill wz.pts (N*4 records). Returns N or a WZ_ERR_*. */
static int wz_geometry(wz_slot_t *s)
{
    size_t len = WPU_GEOM_REQ_BYTES, got = 0;
    uint8_t *q = wz.req;
    q[0] = s->builtin; q[1] = wz.ax; q[2] = wz.ay; q[3] = wz.az;
    q[4] = (uint8_t)wz.vpw; q[5] = (uint8_t)(wz.vpw >> 8); q[6] = wz.vph;
    q[7] = wz.asx; q[8] = wz.asy; q[9] = 0; q[10] = 1; q[11] = 0;
    if (s->builtin == 0xFF) {
        uint8_t i;
        q[9] = s->nv;
        for (i = 0; i < s->nv; i++) {
            q[12 + 3 * i] = (uint8_t)s->v[i][0];
            q[13 + 3 * i] = (uint8_t)s->v[i][1];
            q[14 + 3 * i] = (uint8_t)s->v[i][2];
        }
        len += 3u * s->nv;
    }
    if (wz.engine == WZ_GEOM_WPU) {
        int rc;
        wz.st.wpu_calls++;
        rc = wz.wpu(wz.wpu_user, q, len, wz.pts, sizeof wz.pts, &got);
        if (rc != 0 || got != 4u * s->nv) {
            wz.st.wpu_errors++;
            wz.st.last_err = WZ_ERR_GEOM;
            return WZ_ERR_GEOM;
        }
        wz.st.bytes_in += (uint32_t)len;
        wz.st.bytes_out += (uint32_t)got;
        if (s->builtin == 0xFF) wz.st.upload_inline_bytes += 3u * s->nv;
    } else {
        got = wpu_geom_ref_exec(q, len, wz.pts);
        if (got != 4u * s->nv) return WZ_ERR_ARG;
    }
    return s->nv;
}
static WPU_GEOM_UNUSED int wzDrawMesh(wz_mesh_t h, uint8_t mode)
{
    wz_slot_t *s = wz_lookup(h);
    int n;
    uint8_t k;
    if (s == NULL) return WZ_ERR_STALE;
    if (mode != WZ_LINES) return WZ_ERR_UNSUPPORTED;
    n = wz_geometry(s);
    if (n < 0) return n;
    for (k = 0; k < s->ne; k++) {
        const uint8_t *a = wz.pts + 4u * s->e[k][0], *b = wz.pts + 4u * s->e[k][1];
        wz.be->draw_edge((int16_t)(a[0] | ((a[3] & 3u) << 8)), a[1],
                         (int16_t)(b[0] | ((b[3] & 3u) << 8)), b[1],
                         a[2] < b[2] ? a[2] : b[2]);
    }
    for (k = 0; k < s->nv; k++) {
        const uint8_t *a = wz.pts + 4u * k;
        wz.be->draw_vertex((int16_t)(a[0] | ((a[3] & 3u) << 8)), a[1], a[2]);
    }
    wz.st.draws++;
    return WZ_OK;
}
static WPU_GEOM_UNUSED void wzSwapBuffers(void)
{
    if (wz.be) (void)wz.be->end_frame();
    if (wz.present) wz.present();
}
static WPU_GEOM_UNUSED void wzShutdown(void)
{
    uint8_t i;
    for (i = 0; i < WZ_MAX_MESHES; i++) wz.mesh[i].used = 0;
    if (wz.be && wz.be->shutdown) wz.be->shutdown();
    wz.inited = 0;
}
#endif /* WOZGL_H */

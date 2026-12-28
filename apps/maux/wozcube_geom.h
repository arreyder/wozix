/* wozcube_geom.h -- geometry + projection layer (A2-4088, gh#93 Lane B).
 * Pure fixed-point 3D rotation (256-entry sin/cos LUT), cube mesh
 * (8 vertices / 12 edges), and viewport-parameterized perspective
 * projection. Zero terminal/ANSI/HGR assumptions here: any backend
 * (80x24 ASCII, 40x48 Lo-Res, 280x192 HGR, 560x192 DHGR, WozGPU) can
 * consume woz_project() output at its own resolution.
 * Angles are uint8: 256 steps = full turn. Cube half-size 40. */
#ifndef MAUX_WOZCUBE_GEOM_H
#define MAUX_WOZCUBE_GEOM_H
#include <stdint.h>
#include <string.h>

static const int8_t woz_sin256[256] = {
0,3,6,9,12,16,19,22,25,28,31,34,37,40,43,46,
49,51,54,57,60,63,65,68,71,73,76,78,81,83,85,88,
90,92,94,96,98,100,102,104,106,107,109,111,112,113,115,116,
117,118,120,121,122,122,123,124,125,125,126,126,126,127,127,127,
127,127,127,127,126,126,126,125,125,124,123,122,122,121,120,118,
117,116,115,113,112,111,109,107,106,104,102,100,98,96,94,92,
90,88,85,83,81,78,76,73,71,68,65,63,60,57,54,51,
49,46,43,40,37,34,31,28,25,22,19,16,12,9,6,3,
0,-3,-6,-9,-12,-16,-19,-22,-25,-28,-31,-34,-37,-40,-43,-46,
-49,-51,-54,-57,-60,-63,-65,-68,-71,-73,-76,-78,-81,-83,-85,-88,
-90,-92,-94,-96,-98,-100,-102,-104,-106,-107,-109,-111,-112,-113,-115,-116,
-117,-118,-120,-121,-122,-122,-123,-124,-125,-125,-126,-126,-126,-127,-127,-127,
-127,-127,-127,-127,-126,-126,-126,-125,-125,-124,-123,-122,-122,-121,-120,-118,
-117,-116,-115,-113,-112,-111,-109,-107,-106,-104,-102,-100,-98,-96,-94,-92,
-90,-88,-85,-83,-81,-78,-76,-73,-71,-68,-65,-63,-60,-57,-54,-51,
-49,-46,-43,-40,-37,-34,-31,-28,-25,-22,-19,-16,-12,-9,-6,-3,
};

typedef struct {
    uint8_t ax, ay, az;   /* 0..255 full turn */
    uint8_t step;         /* angle increment per frame, 1..16 */
    uint8_t axes;         /* 1 = XYZ, 0 = XY only */
    uint32_t frame;
} woz_state_t;

static void woz_init(woz_state_t *s)
{
    s->ax = 0; s->ay = 0; s->az = 0; s->step = 2; s->axes = 1; s->frame = 0;
}
#if defined(__CC65__)
#define WOZ_UNUSED
#else
#define WOZ_UNUSED __attribute__((unused))
#endif
static WOZ_UNUSED void woz_reset(woz_state_t *s) { woz_init(s); }
static void woz_advance(woz_state_t *s)
{
    s->ax = (uint8_t)(s->ax + s->step);
    s->ay = (uint8_t)(s->ay + (uint8_t)(s->step * 2u));
    if (s->axes) s->az = (uint8_t)(s->az + (uint8_t)(s->step / 2u + 1u));
    s->frame++;
}
/* Rotate one vertex; outputs via pointers. Division >>8 on possibly
 * negative int32: arithmetic shift in practice on both toolchains,
 * magnitude stays >>8 correct for our symmetric range (test-verified). */
static void woz_rotate(const woz_state_t *s, int16_t x, int16_t y, int16_t z,
                       int16_t *ox, int16_t *oy, int16_t *oz)
{
    int cx = woz_sin256[(uint8_t)(s->ax + 64u)], sx = woz_sin256[s->ax];
    int cy = woz_sin256[(uint8_t)(s->ay + 64u)], sy = woz_sin256[s->ay];
    int cz = woz_sin256[(uint8_t)(s->az + 64u)], sz = woz_sin256[s->az];
    int yy = (y * cx - z * sx) >> 7;
    int zz = (y * sx + z * cx) >> 7;
    int xx = (x * cy + zz * sy) >> 7;
    int z2 = (-x * sy + zz * cy) >> 7;
    *ox = (int16_t)((xx * cz - yy * sz) >> 7);
    *oy = (int16_t)((xx * sz + yy * cz) >> 7);
    *oz = (int16_t)(z2 >> 0);
    /* z2/yy were scaled by 128 not 256 in stage1/2: rescale x/y is
     * unnecessary for display; oz kept as computed (range checked). */
}

static const int8_t woz_vert[8][3] = {
    {-40,-40,-40},{40,-40,-40},{-40,40,-40},{40,40,-40},
    {-40,-40,40},{40,-40,40},{-40,40,40},{40,40,40}};
static const uint8_t woz_edges[12][2] = {
    {0,1},{1,3},{3,2},{2,0},{4,5},{5,7},{7,6},{6,4},{0,4},{1,5},{2,6},{3,7}};
/* Render into frame[24][81]: rows 0..22 cube, row 23 HUD. */

/* Projected vertex: integer screen point + depth class
 * 0 = far (z < -15), 1 = mid, 2 = near (z > 15); matches the legacy
 * '.'/'*'/'#' edge shading of wozcube_core.h. */
typedef struct { int16_t x, y; uint8_t depth; } woz_pt_t;

/* Renderer backend interface: geometry/projection feeds points to a
 * backend; backends own pixels/cells. init returns 0 on success. */
typedef struct {
    const char *name;
    uint16_t width, height;
    uint8_t aspect_x, aspect_y;
    int (*init)(void);
    void (*begin_frame)(void);
    void (*draw_edge)(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint8_t depth);
    void (*draw_vertex)(int16_t x, int16_t y, uint8_t depth);
    void (*set_hud)(const char *line);
    int (*end_frame)(void);
    void (*shutdown)(void);
} woz_backend_t;

/* Perspective-project all 8 rotated vertices into out[8] for a
 * vp_w x vp_h viewport. aspect_x/aspect_y (0 treated as 1) scale the
 * x/y spread respectively (pixel-aspect correction for the backend).
 * Constant matches the legacy 80x24 projector: at 80x24 with aspect
 * 1x1, x = 40 + (x*72)/depth exactly (same rational, see core wrapper
 * for the legacy y clamp). Points are clamped into the viewport. */
static WOZ_UNUSED void woz_project(const woz_state_t *s, int vp_w, int vp_h,
                        uint8_t aspect_x, uint8_t aspect_y, woz_pt_t out[8])
{
    int ax = aspect_x ? aspect_x : 1, ay = aspect_y ? aspect_y : 1;
    int i;
    for (i = 0; i < 8; i++) {
        int16_t rx, ry, rz;
        int depth, px, py;
        woz_rotate(s, woz_vert[i][0], woz_vert[i][1], woz_vert[i][2], &rx, &ry, &rz);
        depth = 180 + rz;
        if (depth < 40) depth = 40;
        if (vp_w == 80 && vp_h == 24 && ax == 1 && ay == 1) {
            /* Fast path: identical math to the A2-4083 legacy projector
             * (16-bit mul/div only). Keeps shipped ascii cycles at or
             * below baseline where 32-bit generic scaling would not. */
            px = 40 + (rx * 72) / depth;
            py = 11 + (ry * 36) / depth;
        } else {
            px = vp_w / 2 + (int)(((int32_t)rx * vp_w * 72 * ax) / ((int32_t)depth * 80 * ay));
            py = vp_h / 2 + (int)(((int32_t)ry * vp_h * 36 * ay) / ((int32_t)depth * 24 * ax));
        }
        if (px < 0) px = 0;
        if (px > vp_w - 1) px = vp_w - 1;
        if (py < 0) py = 0;
        if (py > vp_h - 1) py = vp_h - 1;
        out[i].x = (int16_t)px;
        out[i].y = (int16_t)py;
        out[i].depth = rz > 15 ? 2 : (rz < -15 ? 0 : 1);
    }
}
#endif

/* wpu_geom_ref.h -- CPU fixed-point 3D geometry reference for the
 * wpu_mod_v1 geometry module (A2-4098, gh#93 Lane B / gh#17).
 *
 * Bit-exact port of apps/maux/wozcube_geom.h (A2-4083/A2-4088):
 * 256-entry sin LUT, XYZ rotation with >> 7, depth = 180 + rz clamped
 * >= 40, viewport-parameterized perspective projection (with the legacy
 * 80x24/1:1 fast path), depth class 0/1/2, viewport clamping.
 * Portable C99: builds on host cc, arm-none-eabi-gcc and LLVM-MOS.
 * Rotation uses `int` exactly like wozcube_geom.h (16-bit on 65C02; safe
 * for the canonical meshes, whose |coord| <= 40). Inline ABI vertices up
 * to |127| are only exercised on 32-bit int targets (host/M33).
 *
 * Request ABI (12 bytes, little-endian; see wpu_geom_mod.h):
 *   0 mesh_id (0 cube, 1 icosa, 2 torus32, 3 mesh64, 0xFF inline)
 *   1 ax  2 ay  3 az        (uint8 angles, 256 = full turn)
 *   4..5 vp_w (1..560)  6 vp_h (1..192)
 *   7 aspect_x  8 aspect_y  (0 treated as 1; max 16)
 *   9 n_inline (inline mode: 1..64, else 0)
 *  10 version (1)  11 reserved (0)
 *  12.. inline mode only: n_inline * (int8 x, y, z)
 * Response: N * 4 bytes {sx & 0xff, sy, depth_class, flags};
 *   flags bit0..1 = sx >> 8, bit2 = x clamped, bit3 = y clamped,
 *   bit4 = depth clamped to 40. Rejected request -> 0 bytes.
 */
#ifndef WPU_GEOM_REF_H
#define WPU_GEOM_REF_H
#include <stddef.h>
#include <stdint.h>

#define WPU_GEOM_REQ_BYTES 12u
#define WPU_GEOM_MAX_VERTS 64u
#define WPU_GEOM_MAX_VPW 560u
#define WPU_GEOM_MAX_VPH 192u
#define WPU_GEOM_MAX_ASPECT 16u
#define WPU_GEOM_MESH_INLINE 0xFFu
#define WPU_GEOM_MESH_COUNT 4u
#if defined(__GNUC__) || defined(__clang__)
#define WPU_GEOM_UNUSED __attribute__((unused))
#else
#define WPU_GEOM_UNUSED
#endif

static const int8_t wpu_geom_sin256[256] = {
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

static const int8_t wpu_geom_cube_v[8][3] = {
{-40,-40,-40},{40,-40,-40},{-40,40,-40},{40,40,-40},{-40,-40,40},{40,-40,40},{-40,40,40},{40,40,40}};
static const uint8_t wpu_geom_cube_e[12][2] = {
{0,1},{1,3},{3,2},{2,0},{4,5},{5,7},{7,6},{6,4},{0,4},{1,5},{2,6},{3,7}};
static const int8_t wpu_geom_icosa_v[12][3] = {
{0,-24,-39},{-24,-39,0},{-39,0,-24},{0,-24,39},{-24,39,0},{39,0,-24},{0,24,-39},{24,-39,0},{-39,0,24},{0,24,39},{24,39,0},{39,0,24}};
static const uint8_t wpu_geom_icosa_e[30][2] = {
{0,1},{0,2},{0,5},{0,6},{0,7},{1,2},{1,3},{1,7},{1,8},{2,4},{2,6},{2,8},{3,7},{3,8},{3,9},{3,11},{4,6},{4,8},{4,9},{4,10},{5,6},{5,7},{5,10},{5,11},{6,10},{7,11},{8,9},{9,10},{9,11},{10,11}};
static const int8_t wpu_geom_torus32_v[32][3] = {
{40,0,0},{30,0,10},{20,0,0},{30,0,-10},{28,28,0},{21,21,10},{14,14,0},{21,21,-10},{0,40,0},{0,30,10},{0,20,0},{0,30,-10},{-28,28,0},{-21,21,10},{-14,14,0},{-21,21,-10},{-40,0,0},{-30,0,10},{-20,0,0},{-30,0,-10},{-28,-28,0},{-21,-21,10},{-14,-14,0},{-21,-21,-10},{0,-40,0},{0,-30,10},{0,-20,0},{0,-30,-10},{28,-28,0},{21,-21,10},{14,-14,0},{21,-21,-10}};
static const uint8_t wpu_geom_torus32_e[64][2] = {
{0,4},{0,1},{1,5},{1,2},{2,6},{2,3},{3,7},{3,0},{4,8},{4,5},{5,9},{5,6},{6,10},{6,7},{7,11},{7,4},{8,12},{8,9},{9,13},{9,10},{10,14},{10,11},{11,15},{11,8},{12,16},{12,13},{13,17},{13,14},{14,18},{14,15},{15,19},{15,12},{16,20},{16,17},{17,21},{17,18},{18,22},{18,19},{19,23},{19,16},{20,24},{20,21},{21,25},{21,22},{22,26},{22,23},{23,27},{23,20},{24,28},{24,25},{25,29},{25,26},{26,30},{26,27},{27,31},{27,24},{28,0},{28,29},{29,1},{29,30},{30,2},{30,31},{31,3},{31,28}};
static const int8_t wpu_geom_mesh64_v[64][3] = {
{40,0,0},{36,0,8},{28,0,12},{20,0,8},{16,0,0},{20,0,-8},{28,0,-12},{36,0,-8},{28,28,0},{26,26,8},{20,20,12},{14,14,8},{11,11,0},{14,14,-8},{20,20,-12},{26,26,-8},{0,40,0},{0,36,8},{0,28,12},{0,20,8},{0,16,0},{0,20,-8},{0,28,-12},{0,36,-8},{-28,28,0},{-26,26,8},{-20,20,12},{-14,14,8},{-11,11,0},{-14,14,-8},{-20,20,-12},{-26,26,-8},{-40,0,0},{-36,0,8},{-28,0,12},{-20,0,8},{-16,0,0},{-20,0,-8},{-28,0,-12},{-36,0,-8},{-28,-28,0},{-26,-26,8},{-20,-20,12},{-14,-14,8},{-11,-11,0},{-14,-14,-8},{-20,-20,-12},{-26,-26,-8},{0,-40,0},{0,-36,8},{0,-28,12},{0,-20,8},{0,-16,0},{0,-20,-8},{0,-28,-12},{0,-36,-8},{28,-28,0},{26,-26,8},{20,-20,12},{14,-14,8},{11,-11,0},{14,-14,-8},{20,-20,-12},{26,-26,-8}};
static const uint8_t wpu_geom_mesh64_e[128][2] = {
{0,8},{0,1},{1,9},{1,2},{2,10},{2,3},{3,11},{3,4},{4,12},{4,5},{5,13},{5,6},{6,14},{6,7},{7,15},{7,0},{8,16},{8,9},{9,17},{9,10},{10,18},{10,11},{11,19},{11,12},{12,20},{12,13},{13,21},{13,14},{14,22},{14,15},{15,23},{15,8},{16,24},{16,17},{17,25},{17,18},{18,26},{18,19},{19,27},{19,20},{20,28},{20,21},{21,29},{21,22},{22,30},{22,23},{23,31},{23,16},{24,32},{24,25},{25,33},{25,26},{26,34},{26,27},{27,35},{27,28},{28,36},{28,29},{29,37},{29,30},{30,38},{30,31},{31,39},{31,24},{32,40},{32,33},{33,41},{33,34},{34,42},{34,35},{35,43},{35,36},{36,44},{36,37},{37,45},{37,38},{38,46},{38,39},{39,47},{39,32},{40,48},{40,41},{41,49},{41,42},{42,50},{42,43},{43,51},{43,44},{44,52},{44,45},{45,53},{45,46},{46,54},{46,47},{47,55},{47,40},{48,56},{48,49},{49,57},{49,50},{50,58},{50,51},{51,59},{51,52},{52,60},{52,53},{53,61},{53,54},{54,62},{54,55},{55,63},{55,48},{56,0},{56,57},{57,1},{57,58},{58,2},{58,59},{59,3},{59,60},{60,4},{60,61},{61,5},{61,62},{62,6},{62,63},{63,7},{63,56}};

typedef struct {
    const char *name;
    const int8_t (*v)[3];
    const uint8_t (*e)[2];
    uint8_t nv, ne;
} wpu_geom_mesh_t;

static const wpu_geom_mesh_t wpu_geom_meshes[WPU_GEOM_MESH_COUNT] = {
    {"cube", wpu_geom_cube_v, wpu_geom_cube_e, 8, 12},
    {"icosa", wpu_geom_icosa_v, wpu_geom_icosa_e, 12, 30},
    {"torus32", wpu_geom_torus32_v, wpu_geom_torus32_e, 32, 64},
    {"mesh64", wpu_geom_mesh64_v, wpu_geom_mesh64_e, 64, 128},
};

/* Project n vertices; writes n*4 response bytes. Mirrors woz_rotate() +
 * woz_project() exactly (aspect args already defaulted 0 -> 1). */
static WPU_GEOM_UNUSED void wpu_geom_ref_project(const int8_t (*v)[3], uint8_t n, uint8_t ax,
                                 uint8_t ay, uint8_t az, int vp_w, int vp_h,
                                 int asx, int asy, uint8_t *out)
{
    int cx = wpu_geom_sin256[(uint8_t)(ax + 64u)], sx = wpu_geom_sin256[ax];
    int cy = wpu_geom_sin256[(uint8_t)(ay + 64u)], sy = wpu_geom_sin256[ay];
    int cz = wpu_geom_sin256[(uint8_t)(az + 64u)], sz = wpu_geom_sin256[az];
    uint8_t i;
    for (i = 0; i < n; i++) {
        int x = v[i][0], y = v[i][1], z = v[i][2];
        int yy = (y * cx - z * sx) >> 7;
        int zz = (y * sx + z * cx) >> 7;
        int xx = (x * cy + zz * sy) >> 7;
        int z2 = (-x * sy + zz * cy) >> 7;
        int16_t rx = (int16_t)((xx * cz - yy * sz) >> 7);
        int16_t ry = (int16_t)((xx * sz + yy * cz) >> 7);
        int16_t rz = (int16_t)z2;
        int depth = 180 + rz, px, py;
        uint8_t fl = 0;
        if (depth < 40) { depth = 40; fl |= 16u; }
        if (vp_w == 80 && vp_h == 24 && asx == 1 && asy == 1) {
            px = 40 + (rx * 72) / depth;
            py = 11 + (ry * 36) / depth;
        } else {
            px = vp_w / 2 + (int)(((int32_t)rx * vp_w * 72 * asx) /
                                  ((int32_t)depth * 80 * asy));
            py = vp_h / 2 + (int)(((int32_t)ry * vp_h * 36 * asy) /
                                  ((int32_t)depth * 24 * asx));
        }
        if (px < 0) { px = 0; fl |= 4u; }
        if (px > vp_w - 1) { px = vp_w - 1; fl |= 4u; }
        if (py < 0) { py = 0; fl |= 8u; }
        if (py > vp_h - 1) { py = vp_h - 1; fl |= 8u; }
        out[i * 4u + 0u] = (uint8_t)(px & 0xff);
        out[i * 4u + 1u] = (uint8_t)py;
        out[i * 4u + 2u] = (uint8_t)(rz > 15 ? 2 : (rz < -15 ? 0 : 1));
        out[i * 4u + 3u] = (uint8_t)(fl | (uint8_t)((unsigned)px >> 8));
    }
}

/* Full request decode + validation (same ABI as the WPU module).
 * Returns response length (N*4) or 0 on reject. */
static WPU_GEOM_UNUSED size_t wpu_geom_ref_exec(const uint8_t *in, size_t in_len, uint8_t *out)
{
    unsigned vpw, vph, asx, asy, nin, mesh;
    if (in == NULL || in_len < WPU_GEOM_REQ_BYTES)
        return 0;
    mesh = in[0];
    vpw = (unsigned)in[4] | ((unsigned)in[5] << 8);
    vph = in[6];
    asx = in[7] ? in[7] : 1u;
    asy = in[8] ? in[8] : 1u;
    nin = in[9];
    if (in[10] != 1u || in[11] != 0u)
        return 0;
    if (asx > WPU_GEOM_MAX_ASPECT || asy > WPU_GEOM_MAX_ASPECT)
        return 0;
    if (vpw == 0 || vpw > WPU_GEOM_MAX_VPW || vph == 0 || vph > WPU_GEOM_MAX_VPH)
        return 0;
    if (mesh == WPU_GEOM_MESH_INLINE) {
        if (nin == 0 || nin > WPU_GEOM_MAX_VERTS ||
            in_len != WPU_GEOM_REQ_BYTES + 3u * nin)
            return 0;
        wpu_geom_ref_project((const int8_t (*)[3])(const void *)(in + 12),
                             (uint8_t)nin, in[1], in[2], in[3], (int)vpw,
                             (int)vph, (int)asx, (int)asy, out);
        return 4u * nin;
    }
    if (nin != 0 || in_len != WPU_GEOM_REQ_BYTES || mesh >= WPU_GEOM_MESH_COUNT)
        return 0;
    wpu_geom_ref_project(wpu_geom_meshes[mesh].v, wpu_geom_meshes[mesh].nv,
                         in[1], in[2], in[3], (int)vpw, (int)vph, (int)asx,
                         (int)asy, out);
    return 4u * wpu_geom_meshes[mesh].nv;
}

#endif /* WPU_GEOM_REF_H */

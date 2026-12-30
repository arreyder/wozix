/* wpu_gfx_core.c -- portable C99 rendering core. See wpu_gfx_core.h.
 * Transform arithmetic mirrors wpu_geom_ref.h exactly (sin256, >>7,
 * depth=180+rz clamped >=40) so host/RP2350 projections agree bit-for-bit.
 * Zero heap, zero libc beyond mem*, no x86-isms (ARM Cortex-M33 clean). */
#include "wpu_gfx_core.h"
#include "wpu_geom_ref.h" /* sin256 + built-in mesh tables (parity source) */
#include <string.h>

const uint8_t wpu_gfx_bayer4[16] = {0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};

/* Cube outward faces (CCW seen from outside), vertex order per geom_ref. */
static const uint8_t cube_tris[12][3] = {
 {0,2,3},{0,3,1}, {4,5,7},{4,7,6}, {0,1,5},{0,5,4},
 {2,6,7},{2,7,3}, {0,4,6},{0,6,2}, {1,3,7},{1,7,5}};

/* Slot generations are 20-bit handle fields (never 0); wrap within 20 bits. */
static uint32_t next_slot_gen(uint32_t gen) {
    gen = (gen + 1u) & 0xFFFFFu;
    return gen ? gen : 1u;
}

void wpu_gfx_init(wpu_gfx_ctx_t *ctx) {
    uint32_t i; if (!ctx) return;
    memset(ctx, 0, sizeof *ctx);
    for (i = 0; i < WPU_GFX_MAX_SLOTS; i++) ctx->slots[i].gen = 1;
    ctx->hgr_shadow_valid[0] = 0;
    ctx->hgr_shadow_valid[1] = 0;
    ctx->hgr_dst_page = 0;
    ctx->span_merge_gap = WPU_GFX_SPAN_MERGE_GAP;
    ctx->span_whole_row = WPU_GFX_SPAN_WHOLE_ROW_DEFAULT;
}
size_t wpu_gfx_ctx_bytes(void) { return sizeof(wpu_gfx_ctx_t); }

void wpu_gfx_owner_exit(wpu_gfx_ctx_t *ctx, uint32_t owner_id) {
    uint32_t i; if (!ctx || !owner_id) return;
    for (i = 0; i < WPU_GFX_MAX_SLOTS; i++) {
        wpu_gfx_slot_t *s = &ctx->slots[i];
        if (s->active && s->owner_id == owner_id) {
            s->active = 0; s->owner_id = 0; s->kind = WPU_GFX_KIND_NONE;
            s->gen = next_slot_gen(s->gen);
            memset(ctx->mesh_v[i], 0, sizeof ctx->mesh_v[i]);
            memset(ctx->tex[i], 0, sizeof ctx->tex[i]);
        }
    }
}
static wpu_gfx_status_t slot_find(const wpu_gfx_ctx_t *ctx, uint32_t owner,
    uint32_t handle, wpu_gfx_kind_t kind, uint32_t *idx) {
    uint32_t s = WPU_GFX_HANDLE_SLOT(handle);
    const wpu_gfx_slot_t *sl;
    if (!ctx || !owner || !handle) return WPU_GFX_ERR_PARAM;
    if (s >= WPU_GFX_MAX_SLOTS) return WPU_GFX_ERR_STALE;
    sl = &ctx->slots[s];
    if (!sl->active || (sl->gen & 0xFFFFFu) != WPU_GFX_HANDLE_GEN(handle) ||
        WPU_GFX_HANDLE_GEN(handle) == 0) return WPU_GFX_ERR_STALE;
    if (kind != WPU_GFX_KIND_NONE && sl->kind != (uint8_t)kind) return WPU_GFX_ERR_STALE;
    if (sl->owner_id != owner) return WPU_GFX_ERR_OWNER;
    *idx = s; return WPU_GFX_OK;
}
wpu_gfx_status_t wpu_gfx_validate(const wpu_gfx_ctx_t *ctx, uint32_t owner,
                                  uint32_t handle, wpu_gfx_kind_t kind) {
    uint32_t i; return slot_find(ctx, owner, handle, kind, &i);
}
static wpu_gfx_status_t slot_alloc(wpu_gfx_ctx_t *ctx, uint32_t owner,
    wpu_gfx_kind_t kind, uint32_t *handle_out, uint32_t *idx_out) {
    uint32_t i;
    if (!ctx || !owner || !handle_out) return WPU_GFX_ERR_PARAM;
    for (i = 0; i < WPU_GFX_MAX_SLOTS; i++) if (!ctx->slots[i].active) {
        wpu_gfx_slot_t *s = &ctx->slots[i];
        memset(&ctx->mesh_v[i], 0, sizeof ctx->mesh_v[i]);
        memset(&ctx->tex[i], 0, sizeof ctx->tex[i]);
        s->owner_id = owner; s->active = 1; s->kind = (uint8_t)kind;
        s->nv = 0; s->nt = 0; s->ne = 0; s->tex_w = 0; s->tex_h = 0;
        s->gen &= 0xFFFFFu; if (s->gen == 0) s->gen = 1;
        *handle_out = ((uint32_t)kind << 28) | (s->gen << 8) | i;
        *idx_out = i; return WPU_GFX_OK;
    }
    return WPU_GFX_ERR_FULL;
}
wpu_gfx_status_t wpu_gfx_mesh_create(wpu_gfx_ctx_t *ctx, uint32_t owner,
    const int8_t verts[][3], uint8_t nv, const uint8_t *edges, uint8_t ne,
    const uint8_t *tris, uint8_t nt, uint32_t *handle_out) {
    uint32_t idx; wpu_gfx_status_t st; uint32_t i;
    if (!verts || nv == 0 || nv > WPU_GFX_MAX_MESH_VERTS ||
        nt > WPU_GFX_MAX_MESH_TRIS || (ne && !edges) || (nt && !tris))
        return WPU_GFX_ERR_PARAM;
    st = slot_alloc(ctx, owner, WPU_GFX_KIND_MESH, handle_out, &idx);
    if (st != WPU_GFX_OK) return st;
    for (i = 0; i < nv; i++) memcpy(ctx->mesh_v[idx][i], verts[i], 3);
    for (i = 0; i < ne && i < WPU_GFX_MAX_MESH_TRIS; i++)
        memcpy(ctx->mesh_e[idx][i], edges + 2*i, 2);
    for (i = 0; i < nt; i++) memcpy(ctx->mesh_t[idx][i], tris + 3*i, 3);
    ctx->slots[idx].nv = nv; ctx->slots[idx].nt = nt; ctx->slots[idx].ne = (uint8_t)(ne > WPU_GFX_MAX_MESH_TRIS ? WPU_GFX_MAX_MESH_TRIS : ne);
    (void)ne; return WPU_GFX_OK;
}
wpu_gfx_status_t wpu_gfx_texture_create(wpu_gfx_ctx_t *ctx, uint32_t owner,
    const uint8_t *texels, uint16_t w, uint16_t h, uint32_t *handle_out) {
    uint32_t idx; wpu_gfx_status_t st;
    if (!texels || !w || !h || (uint32_t)w * h > WPU_GFX_MAX_TEXELS)
        return WPU_GFX_ERR_PARAM;
    st = slot_alloc(ctx, owner, WPU_GFX_KIND_TEXTURE, handle_out, &idx);
    if (st != WPU_GFX_OK) return st;
    memcpy(ctx->tex[idx], texels, (size_t)w * h);
    ctx->slots[idx].tex_w = w; ctx->slots[idx].tex_h = h; return WPU_GFX_OK;
}
wpu_gfx_status_t wpu_gfx_mesh_destroy(wpu_gfx_ctx_t *ctx, uint32_t owner, uint32_t handle) {
    uint32_t idx; wpu_gfx_status_t st = slot_find(ctx, owner, handle, WPU_GFX_KIND_NONE, &idx);
    wpu_gfx_slot_t *s;
    if (st != WPU_GFX_OK) return st;
    s = &ctx->slots[idx]; s->active = 0; s->owner_id = 0; s->kind = WPU_GFX_KIND_NONE;
    s->gen = next_slot_gen(s->gen);
    memset(ctx->mesh_v[idx], 0, sizeof ctx->mesh_v[idx]);
    memset(ctx->tex[idx], 0, sizeof ctx->tex[idx]);
    return WPU_GFX_OK;
}
wpu_gfx_status_t wpu_gfx_builtin_mesh(wpu_gfx_ctx_t *ctx, uint32_t owner,
                                      uint8_t mesh_id, uint32_t *handle_out) {
    uint8_t tris[WPU_GFX_MAX_MESH_TRIS * 3]; uint8_t nt = 0; uint32_t i;
    if (mesh_id >= WPU_GEOM_MESH_COUNT) return WPU_GFX_ERR_PARAM;
    if (mesh_id == 0) { /* cube */
        memcpy(tris, cube_tris, sizeof cube_tris); nt = 12;
    } else if (mesh_id == 2) { /* torus32: 8 sectors x 4 tube pts; outward CCW matching cube */
        for (i = 0; i < 8; i++) {
            uint32_t a = i * 4, b = ((i + 1) & 7) * 4, t;
            for (t = 0; t < 4; t++) {
                uint32_t t2 = (t + 1) & 3;
                tris[3*nt+0]=(uint8_t)(a+t); tris[3*nt+1]=(uint8_t)(b+t); tris[3*nt+2]=(uint8_t)(b+t2); nt++;
                tris[3*nt+0]=(uint8_t)(a+t); tris[3*nt+1]=(uint8_t)(b+t2); tris[3*nt+2]=(uint8_t)(a+t2); nt++;
            }
        }
    }
    return wpu_gfx_mesh_create(ctx, owner, wpu_geom_meshes[mesh_id].v,
        wpu_geom_meshes[mesh_id].nv, &wpu_geom_meshes[mesh_id].e[0][0],
        wpu_geom_meshes[mesh_id].ne, nt ? tris : NULL, nt, handle_out);
}

/* --- transform/project (geom_ref parity arithmetic) --- */
void wpu_gfx_transform(const int8_t verts[][3], uint8_t n, uint8_t ax, uint8_t ay,
                       uint8_t az, wpu_gfx_v3_t *rot) {
    int cx = wpu_geom_sin256[(uint8_t)(ax + 64u)], sx = wpu_geom_sin256[ax];
    int cy = wpu_geom_sin256[(uint8_t)(ay + 64u)], sy = wpu_geom_sin256[ay];
    int cz = wpu_geom_sin256[(uint8_t)(az + 64u)], sz = wpu_geom_sin256[az];
    uint8_t i;
    for (i = 0; i < n; i++) {
        int x = verts[i][0], y = verts[i][1], z = verts[i][2];
        int yy = (y * cx - z * sx) >> 7;
        int zz = (y * sx + z * cx) >> 7;
        int xx = (x * cy + zz * sy) >> 7;
        int z2 = (-x * sy + zz * cy) >> 7;
        rot[i].x = (xx * cz - yy * sz) >> 7;
        rot[i].y = (xx * sz + yy * cz) >> 7;
        rot[i].z = z2;
    }
}
void wpu_gfx_project(const wpu_gfx_v3_t *rot, uint8_t n, wpu_gfx_pv_t *out) {
    uint8_t i;
    for (i = 0; i < n; i++) {
        int depth = 180 + (int)rot[i].z;
        if (depth < 40) depth = 40;
        /* 280x192 viewport: same 0.9 / 1.5 scale factors as geom_ref
         * (72/80, 36/24) applied to the larger viewport. Guard band:
         * coordinates are NOT clamped here; rasterizers clip. */
        out[i].sx = (int32_t)(WPU_GFX_W/2) + (rot[i].x * 252) / depth;
        out[i].sy = (int32_t)(WPU_GFX_H/2) + (rot[i].y * 288) / depth;
        out[i].depth = (uint16_t)depth;
        out[i].rz = (int16_t)rot[i].z;
    }
}
/* Packed 4-bpp framebuffer: low nibble = even linear pixel, high = odd. */
static uint8_t fb_get(const wpu_gfx_ctx_t *ctx, uint32_t off) {
    uint8_t b = ctx->fb[ctx->cur][off >> 1];
    return (uint8_t)((off & 1u) ? (b >> 4) : (b & 0xFu));
}
static void fb_set(wpu_gfx_ctx_t *ctx, uint32_t off, uint8_t c) {
    uint8_t *p = &ctx->fb[ctx->cur][off >> 1];
    c &= 0xFu;
    if (off & 1u) *p = (uint8_t)((*p & 0x0Fu) | (uint8_t)(c << 4));
    else *p = (uint8_t)((*p & 0xF0u) | c);
}
void wpu_gfx_clear(wpu_gfx_ctx_t *ctx, uint8_t color) {
    uint8_t c; if (!ctx) return;
    c = (uint8_t)(color & 0xFu);
    memset(ctx->fb[ctx->cur], (uint8_t)(c | (uint8_t)(c << 4)), WPU_GFX_FB_BYTES);
    memset(ctx->zb, 0xFF, sizeof ctx->zb);
}
void wpu_gfx_swap(wpu_gfx_ctx_t *ctx) { if (ctx) ctx->cur ^= 1u; }
uint8_t wpu_gfx_peek(const wpu_gfx_ctx_t *ctx, uint16_t x, uint16_t y) {
    if (!ctx || x >= WPU_GFX_W || y >= WPU_GFX_H) return 0;
    return fb_get(ctx, (uint32_t)y * WPU_GFX_W + x);
}
void wpu_gfx_plot(wpu_gfx_ctx_t *ctx, int32_t x, int32_t y, uint8_t color) {
    if (!ctx || x < 0 || y < 0 || x >= (int32_t)WPU_GFX_W || y >= (int32_t)WPU_GFX_H) return;
    fb_set(ctx, (uint32_t)y * WPU_GFX_W + (uint32_t)x, color);
}
/* Bresenham with guard-band rejection: both ends far outside -> skip. */
static void line(wpu_gfx_ctx_t *ctx, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint8_t c) {
    int32_t dx, dy, sx, sy, err, e2;
    if ((x0 < -280 && x1 < -280) || (x0 > 560 && x1 > 560) ||
        (y0 < -192 && y1 < -192) || (y0 > 384 && y1 > 384)) return;
    dx = x1 > x0 ? x1 - x0 : x0 - x1; dy = y1 > y0 ? y1 - y0 : y0 - y1;
    sx = x0 < x1 ? 1 : -1; sy = y0 < y1 ? 1 : -1; err = dx - dy;
    for (;;) {
        wpu_gfx_plot(ctx, x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}
static int setup_mesh(wpu_gfx_ctx_t *ctx, uint32_t owner, uint32_t mesh,
    uint8_t ax, uint8_t ay, uint8_t az, uint32_t *idx, wpu_gfx_pv_t *pv, wpu_gfx_v3_t *rot) {
    wpu_gfx_status_t st = slot_find(ctx, owner, mesh, WPU_GFX_KIND_MESH, idx);
    if (st != WPU_GFX_OK) return 0;
    wpu_gfx_transform(ctx->mesh_v[*idx], ctx->slots[*idx].nv, ax, ay, az, rot);
    wpu_gfx_project(rot, ctx->slots[*idx].nv, pv);
    return 1;
}
void wpu_gfx_draw_wireframe(wpu_gfx_ctx_t *ctx, uint32_t owner, uint32_t mesh,
                            uint8_t ax, uint8_t ay, uint8_t az, uint8_t color) {
    uint32_t idx, i; wpu_gfx_pv_t pv[WPU_GFX_MAX_MESH_VERTS]; wpu_gfx_v3_t rot[WPU_GFX_MAX_MESH_VERTS];
    if (!ctx || !setup_mesh(ctx, owner, mesh, ax, ay, az, &idx, pv, rot)) return;
    for (i = 0; i < ctx->slots[idx].ne; i++) {
        uint8_t a = ctx->mesh_e[idx][i][0], b = ctx->mesh_e[idx][i][1];
        if (a >= ctx->slots[idx].nv || b >= ctx->slots[idx].nv) continue;
        line(ctx, pv[a].sx, pv[a].sy, pv[b].sx, pv[b].sy, color);
    }
}

/* Scanline flat-shaded triangle: backface culling is done by caller via
 * rotated-normal sign (outward nz < 0 faces viewer at -Z). Z buffer stores
 * raw projected depth = 180+rz (clamped >=40): smaller depth is nearer, so
 * the existing zb[off] < test keeps the nearest polygon. */
static uint8_t shade_for(int32_t nz, uint8_t base, int use_bayer, int32_t x, int32_t y) {
    int32_t inten = nz; /* -127..127 */
    int32_t v;
    if (inten < 0) inten = 0;
    v = (inten * 15) / 127; /* 0..15 */
    if (!use_bayer) return (uint8_t)(((base & 0xFu) * (v + 1)) / 16);
    {
        int32_t t = wpu_gfx_bayer4[(y & 3) * 4 + (x & 3)];
        int32_t out = v + ((t > 8) ? 1 : 0);
        if (out > 15) out = 15;
        return (uint8_t)(((base & 0xFu) * (out + 1)) / 16);
    }
}
static uint32_t gfx_isqrt(uint32_t x) { uint32_t r = 0, b = 1u << 30; while (b > x) b >>= 2; while (b) { if (x >= r + b) { x -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; } return r; }
static void tri(wpu_gfx_ctx_t *ctx, const wpu_gfx_pv_t *a, const wpu_gfx_pv_t *b,
                const wpu_gfx_pv_t *c, int32_t nz, uint8_t base, int use_bayer) {
    const wpu_gfx_pv_t *p[3];
    int32_t miny, maxy, y, x;
    int32_t area2 = (b->sx - a->sx) * (c->sy - a->sy) - (c->sx - a->sx) * (b->sy - a->sy);
    if (area2 == 0) return;
    p[0] = a; p[1] = b; p[2] = c;
    miny = a->sy; if (b->sy < miny) miny = b->sy; if (c->sy < miny) miny = c->sy;
    maxy = a->sy; if (b->sy > maxy) maxy = b->sy; if (c->sy > maxy) maxy = c->sy;
    if (miny < 0) miny = 0;
    if (maxy >= (int32_t)WPU_GFX_H) maxy = (int32_t)WPU_GFX_H - 1;
    for (y = miny; y <= maxy; y++) {
        /* edge intersections at this y (3 edges, barycentric-free spans) */
        int32_t xs[3]; int n = 0, e;
        for (e = 0; e < 3; e++) {
            const wpu_gfx_pv_t *u = p[e], *v = p[(e+1)%3];
            if (u->sy == v->sy) continue;
            if ((y >= u->sy && y < v->sy) || (y >= v->sy && y < u->sy)) {
                int32_t tnum = y - u->sy, tden = v->sy - u->sy;
                xs[n++] = u->sx + (v->sx - u->sx) * tnum / tden;
            }
        }
        if (n < 2) continue;
        if (xs[0] > xs[1]) { int32_t t = xs[0]; xs[0] = xs[1]; xs[1] = t; }
        /* depth at span: interpolate vertex depths by y along longest edge approx */
        {
            uint16_t dmid = (uint16_t)(((int32_t)a->depth + b->depth + c->depth) / 3);
            uint16_t zbv = dmid; /* raw depth: smaller = nearer (viewer at -Z) */
            int32_t x0 = xs[0] < 0 ? 0 : xs[0];
            int32_t x1 = xs[1] >= (int32_t)WPU_GFX_W ? (int32_t)WPU_GFX_W - 1 : xs[1];
            for (x = x0; x <= x1; x++) {
                uint32_t off = (uint32_t)y * WPU_GFX_W + (uint32_t)x;
                if (zbv < ctx->zb[off]) {
                    ctx->zb[off] = zbv;
                    fb_set(ctx, off, shade_for(nz, base, use_bayer, x, y));
                }
            }
        }
    }
}
void wpu_gfx_draw_solid(wpu_gfx_ctx_t *ctx, uint32_t owner, uint32_t mesh,
                        uint8_t ax, uint8_t ay, uint8_t az, uint8_t base_color,
                        int use_bayer) {
    uint32_t idx, ti; wpu_gfx_pv_t pv[WPU_GFX_MAX_MESH_VERTS]; wpu_gfx_v3_t rot[WPU_GFX_MAX_MESH_VERTS];
    if (!ctx || !setup_mesh(ctx, owner, mesh, ax, ay, az, &idx, pv, rot)) return;
    for (ti = 0; ti < ctx->slots[idx].nt; ti++) {
        uint8_t ia = ctx->mesh_t[idx][ti][0], ib = ctx->mesh_t[idx][ti][1], ic = ctx->mesh_t[idx][ti][2];
        int32_t ux, uy, uz, vx, vy, vz, nz;
        if (ia >= ctx->slots[idx].nv || ib >= ctx->slots[idx].nv || ic >= ctx->slots[idx].nv) continue;
        ux = rot[ib].x - rot[ia].x; uy = rot[ib].y - rot[ia].y; uz = rot[ib].z - rot[ia].z;
        vx = rot[ic].x - rot[ia].x; vy = rot[ic].y - rot[ia].y; vz = rot[ic].z - rot[ia].z;
        nz = ux * vy - uy * vx; /* z-component of outward normal */
        if (nz >= 0) continue;  /* cull faces pointing away from viewer at -Z */
        {
            /* angle-normalize: cos = (-nz) / (|u| |v|) in 0..127 (area-free) */
            int32_t lu = gfx_isqrt((uint32_t)(ux*ux + uy*uy + uz*uz));
            int32_t lv = gfx_isqrt((uint32_t)(vx*vx + vy*vy + vz*vz));
            int64_t nzn = -(int64_t)nz;
            int32_t nl = (lu && lv) ? (int32_t)((nzn * 127) / ((int64_t)lu * lv)) : 0;
            if (nl > 127) nl = 127;
            if (nl < 0) nl = 0;
            tri(ctx, &pv[ia], &pv[ib], &pv[ic], nl, base_color, use_bayer);
        }
    }
}
/* Demo 3 (gh#94): synthetic corridor -- nested wall rectangles receding
 * to a vanishing point, floor/ceiling quads flat-shaded, animated by
 * `frame` (door offset scrolls one cell per 16 frames). */
void wpu_gfx_render_maze(wpu_gfx_ctx_t *ctx, uint8_t frame) {
    int32_t k, cx = 140 + (int32_t)(((frame & 15) - 8) * 2), cy = 96;
    if (!ctx) return;
    wpu_gfx_clear(ctx, 0);
    for (k = 8; k >= 1; k--) {
        int32_t hw = k * 22, hh = k * 13, ph = frame & 3;
        uint8_t wall = (uint8_t)(8 + ((k + ph) & 1));
        int32_t x0 = cx - hw, x1 = cx + hw, y0 = cy - hh, y1 = cy + hh, x, y;
        for (x = x0; x <= x1; x++) { wpu_gfx_plot(ctx, x, y0, wall); wpu_gfx_plot(ctx, x, y1, wall); }
        for (y = y0; y <= y1; y++) { wpu_gfx_plot(ctx, x0, y, wall); wpu_gfx_plot(ctx, x1, y, wall ^ 2); }
        if (k == 1) for (y = y0; y <= y1; y++) for (x = x0; x <= x1; x++) wpu_gfx_plot(ctx, x, y, 4);
    }
    line(ctx, 0, 191, 140, 96, 15); line(ctx, 279, 191, 140, 96, 15);
    line(ctx, 0, 0, 140, 96, 7); line(ctx, 279, 0, 140, 96, 7);
}
uint32_t wpu_gfx_hgr_byte_offset(uint16_t x, uint16_t y) {
    /* Authoritative interleave (apps/diag/dhgrtest.s row_addr,
     * apps/common/hgrrow.inc): low3 bits -> *1024, bit3 -> *128,
     * bits4-5 -> *256, bits6-7 -> *40. Max offset 8183 < 8192. */
    return (uint32_t)(y & 7) * 1024u + (uint32_t)((y >> 3) & 1) * 128u +
           (uint32_t)((y >> 4) & 3) * 256u + (uint32_t)(y >> 6) * 40u +
           (uint32_t)(x / 7);
}
void wpu_gfx_encode_hgr(const wpu_gfx_ctx_t *ctx, uint8_t out[WPU_GFX_HGR_BYTES]) {
    uint16_t x, y;
    if (!ctx || !out) return;
    memset(out, 0, WPU_GFX_HGR_BYTES);
    for (y = 0; y < WPU_GFX_H; y++) for (x = 0; x < WPU_GFX_W; x++) {
        uint8_t v = fb_get(ctx, (uint32_t)y * WPU_GFX_W + x);
        uint32_t bo = wpu_gfx_hgr_byte_offset(x, y);
        if (v >= 8) out[bo] |= (uint8_t)(1u << (x % 7));
        if (v >= 12) out[bo] |= 0x80u; /* palette bit */
    }
}
void wpu_gfx_encode_dlo(const wpu_gfx_ctx_t *ctx, uint8_t out[WPU_GFX_DLORES_BYTES]) {
    uint16_t x, y;
    if (!ctx || !out) return;
    memset(out, 0, WPU_GFX_DLORES_BYTES);
    for (y = 0; y < WPU_GFX_DLORES_H; y++) for (x = 0; x < WPU_GFX_DLORES_W; x++) {
        /* source is the top-left 80x48 of the 280x192 buffer scaled by
         * sampling every 3rd/4th pixel (documented host-defined mapping
         * for the DLo-Res sink; board layers may resample instead). */
        uint8_t v = fb_get(ctx, (uint32_t)(y * 4) * WPU_GFX_W + (x * 3 + x / 2));
        size_t bo = (size_t)(y / 2) * WPU_GFX_DLORES_W + x;
        if ((y & 1) == 0) out[bo] |= v; else out[bo] |= (uint8_t)(v << 4);
    }
}

/* Emit one span record into a flat image stream. total is the running
 * wire size; when out is NULL or the record exceeds cap, only total is
 * advanced so callers still get an exact *needed value. */
static int span_geom_valid(size_t len, uint32_t row_bytes) {
    /* Wire boff is u8 (row_bytes <=256) and row is u16le (<=65535 rows). */
    if (!row_bytes || row_bytes > 256u) return 0;
    if (len > (size_t)65535u * (size_t)row_bytes) return 0;
    return 1;
}

static size_t span_emit(uint8_t *out, size_t cap, size_t total,
                        uint32_t row, uint32_t boff, size_t clen,
                        const uint8_t *payload) {
    size_t rec = WPU_GFX_SPAN_HDR + clen, base = total;
    total += rec;
    if (out && total <= cap) {
        out[base+0] = (uint8_t)(row & 0xFF);
        out[base+1] = (uint8_t)((row >> 8) & 0xFF);
        out[base+2] = (uint8_t)boff;
        out[base+3] = (uint8_t)clen;
        memcpy(out + base + WPU_GFX_SPAN_HDR, payload, clen);
    }
    return total;
}

size_t wpu_gfx_diff_spans_gap(const uint8_t *cur, const uint8_t *prev, size_t len,
                              uint32_t row_bytes, uint8_t merge_gap, int whole_row,
                              uint8_t *out, size_t cap, size_t *needed) {
    size_t i = 0, total = 0;
    if (!cur || !prev || !span_geom_valid(len, row_bytes)) {
        if (needed) *needed = 0;
        return 0;
    }
    if (merge_gap > WPU_GFX_SPAN_GAP_MAX) merge_gap = WPU_GFX_SPAN_GAP_MAX;
    if (whole_row) {
        size_t pos;
        for (pos = 0; pos < len; pos += row_bytes) {
            size_t clen = len - pos, seg = 0;
            if (clen > row_bytes) clen = row_bytes;
            if (memcmp(cur + pos, prev + pos, clen) == 0) continue;
            while (seg < clen) {
                size_t chunk = clen - seg;
                if (chunk > WPU_GFX_SPAN_MAX_LEN) chunk = WPU_GFX_SPAN_MAX_LEN;
                total = span_emit(out, cap, total, (uint32_t)(pos / row_bytes),
                                  (uint32_t)seg, chunk, cur + pos + seg);
                seg += chunk;
            }
        }
        if (needed) *needed = total;
        if (!out || total > cap) return 0;
        return total;
    }
    while (i < len) {
        size_t rs, re, pos;
        while (i < len && cur[i] == prev[i]) i++;
        if (i >= len) break;
        rs = i;
        {   size_t gap = 0, last = i;
            for (i = rs + 1; i < len; i++) {
                if (cur[i] != prev[i]) { last = i; gap = 0; }
                else if (++gap > merge_gap) break;
            }
            re = last + 1; i = last + 1;
        }
        pos = rs;
        while (pos < re) {
            size_t row = pos / row_bytes, boff = pos % row_bytes;
            size_t clen = re - pos, room = row_bytes - boff;
            if (clen > room) clen = room;
            if (clen > WPU_GFX_SPAN_MAX_LEN) clen = WPU_GFX_SPAN_MAX_LEN;
            total = span_emit(out, cap, total, (uint32_t)row, (uint32_t)boff,
                              clen, cur + pos);
            pos += clen;
        }
    }
    if (needed) *needed = total;
    if (!out || total > cap) return 0;
    return total;
}

size_t wpu_gfx_diff_spans(const uint8_t *cur, const uint8_t *prev, size_t len,
                          uint32_t row_bytes, uint8_t *out, size_t cap,
                          size_t *needed) {
    return wpu_gfx_diff_spans_gap(cur, prev, len, row_bytes,
                                  WPU_GFX_SPAN_MERGE_GAP,
                                  WPU_GFX_SPAN_WHOLE_ROW_DEFAULT,
                                  out, cap, needed);
}

static uint32_t hgr_scanline_offset(uint32_t y)
{
    /* Canonical Apple //e interleave (hgrrow_lo/hi, matches
     * wpu_gfx_hgr_byte_offset(x,y)): low3 -> *1024, bit3 -> *128,
     * bits4-5 -> *256, bits6-7 -> *40. */
    return (y & 7u) * 1024u +
           ((y >> 3) & 1u) * 128u +
           ((y >> 4) & 3u) * 256u +
           (y >> 6) * WPU_GFX_HGR_ROW_BYTES;
}

static size_t hgr_emit_eof(uint8_t *out, size_t cap, size_t total)
{
    size_t base = total;
    total += WPU_GFX_SPAN_HDR;
    if (out && total <= cap) {
        out[base] = 0xFFu;
        out[base + 1] = 0xFFu;
        out[base + 2] = 0u;
        out[base + 3] = 0u;
    }
    return total;
}

/* Canonical logical-scanline HGR diff (A2-4305): only y=0..191 rows at
 * their Apple //e interleaved offsets, 40 visible bytes each, never the
 * 512 screen-hole bytes. Non-empty streams terminate with the 4-byte EOF
 * record {0xFFFF,0,0}. prev==NULL emits a full-page resync. */
size_t wpu_gfx_diff_hgr_scanlines(const uint8_t *cur, const uint8_t *prev,
                                  uint8_t merge_gap, int whole_row,
                                  uint8_t *out, size_t cap, size_t *needed) {
    size_t total = 0;
    uint32_t y;

    if (!cur) {
        if (needed) *needed = 0;
        return 0;
    }
    if (merge_gap > WPU_GFX_SPAN_GAP_MAX) merge_gap = WPU_GFX_SPAN_GAP_MAX;
    for (y = 0; y < WPU_GFX_HGR_SCANLINES; y++) {
        uint32_t base = hgr_scanline_offset(y);
        const uint8_t *cr = cur + base;
        if (whole_row || !prev) {
            if (prev && memcmp(cr, prev + base, WPU_GFX_HGR_ROW_BYTES) == 0)
                continue;
            total = span_emit(out, cap, total, y, 0u,
                              WPU_GFX_HGR_ROW_BYTES, cr);
        } else {
            const uint8_t *pr = prev + base;
            size_t i = 0;
            while (i < WPU_GFX_HGR_ROW_BYTES) {
                size_t rs, re, pos, gap = 0, last;
                while (i < WPU_GFX_HGR_ROW_BYTES && cr[i] == pr[i]) i++;
                if (i >= WPU_GFX_HGR_ROW_BYTES) break;
                rs = i;
                last = i;
                for (i = rs + 1; i < WPU_GFX_HGR_ROW_BYTES; i++) {
                    if (cr[i] != pr[i]) {
                        last = i;
                        gap = 0;
                    } else if (++gap > merge_gap) {
                        break;
                    }
                }
                re = last + 1;
                i = last + 1;
                pos = rs;
                while (pos < re) {
                    size_t clen = re - pos;
                    size_t room = WPU_GFX_HGR_ROW_BYTES - pos;
                    if (clen > room) clen = room;
                    if (clen > WPU_GFX_SPAN_MAX_LEN)
                        clen = WPU_GFX_SPAN_MAX_LEN;
                    total = span_emit(out, cap, total, y, (uint32_t)pos,
                                      clen, cr + pos);
                    pos += clen;
                }
            }
        }
    }
    if (total > 0)
        total = hgr_emit_eof(out, cap, total);
    if (needed) *needed = total;
    if (!out || total > cap) return 0;
    return total;
}

int wpu_gfx_apply_hgr_scanlines(uint8_t *dst, const uint8_t *spans,
                                size_t spans_len) {
    size_t i = 0;

    if (!dst || (!spans && spans_len != 0u)) return -1;
    while (i < spans_len) {
        uint32_t row, boff, slen;
        if (i + WPU_GFX_SPAN_HDR > spans_len) return -1;
        row = spans[i] | ((uint32_t)spans[i + 1] << 8);
        boff = spans[i + 2];
        slen = spans[i + 3];
        if (row == WPU_GFX_SPAN_EOF_ROW) {
            if (boff != 0u || slen != 0u) return -1;
            if (i + WPU_GFX_SPAN_HDR != spans_len) return -1;
            return 0;
        }
        if (row >= WPU_GFX_HGR_SCANLINES || slen == 0u ||
            boff > WPU_GFX_HGR_ROW_BYTES ||
            slen > WPU_GFX_HGR_ROW_BYTES - boff)
            return -1;
        if (i + WPU_GFX_SPAN_HDR + slen > spans_len) return -1;
        memcpy(dst + hgr_scanline_offset(row) + boff,
               spans + i + WPU_GFX_SPAN_HDR, slen);
        i += WPU_GFX_SPAN_HDR + slen;
    }
    return 0;
}

static int pg_visible_y(uint32_t y)
{
    return (y & 0x7Fu) < 0x78u;
}

static size_t pg_emit(uint8_t *out, size_t cap, size_t total, uint8_t v)
{
    if (out && total < cap) out[total] = v;
    return total + 1u;
}

typedef struct {
    uint8_t buf[WPU_GFX_PG_MAX_PAIRS * 2u];
    unsigned n;
} pg_pairs_t;

static void pg_pairs_flush(pg_pairs_t *pp, uint8_t *out, size_t cap,
                           size_t *total)
{
    unsigned i;

    if (pp->n == 0u) return;
    *total = pg_emit(out, cap, *total, (uint8_t)(0x80u | pp->n));
    for (i = 0u; i < pp->n * 2u; i++)
        *total = pg_emit(out, cap, *total, pp->buf[i]);
    pp->n = 0u;
}

static void pg_pairs_add(pg_pairs_t *pp, uint8_t y, uint8_t v,
                         uint8_t *out, size_t cap, size_t *total)
{
    pp->buf[pp->n * 2u] = y;
    pp->buf[pp->n * 2u + 1u] = v;
    pp->n++;
    if (pp->n == WPU_GFX_PG_MAX_PAIRS)
        pg_pairs_flush(pp, out, cap, total);
}

static size_t pg_emit_full_page(uint8_t *out, size_t cap, size_t total,
                                uint8_t page, const uint8_t *cur)
{
    uint32_t seg, off, q;
    size_t base = (size_t)page * 256u;

    total = pg_emit(out, cap, total, (uint8_t)page);
    for (seg = 0u; seg < 2u; seg++) {
        uint32_t start = seg == 0u ? 0u : 128u;
        for (off = 0u; off < 120u; off += WPU_GFX_PG_MAX_RUN) {
            uint32_t k = 120u - off;
            if (k > WPU_GFX_PG_MAX_RUN) k = WPU_GFX_PG_MAX_RUN;
            total = pg_emit(out, cap, total, (uint8_t)k);
            total = pg_emit(out, cap, total, (uint8_t)(start + off));
            for (q = 0u; q < k; q++)
                total = pg_emit(out, cap, total,
                                cur[base + start + off + q]);
        }
    }
    return pg_emit(out, cap, total, 0x00u);
}

/* A2-4318 frozen PG page-grouped RUN+PAIRS encoder. */
size_t wpu_gfx_diff_hgr_pg(const uint8_t *cur, const uint8_t *prev,
                           uint8_t *out, size_t cap, size_t *needed) {
    size_t total = 0u;
    unsigned groups = 0u;
    uint32_t p;

    if (!cur) {
        if (needed) *needed = 0u;
        return 0u;
    }
    for (p = 0u; p < 32u; p++) {
        size_t base = (size_t)p * 256u;
        size_t page_start;
        uint32_t y;
        int any = 0;
        pg_pairs_t pp;

        for (y = 0u; y < 256u; y++) {
            if (pg_visible_y(y) &&
                (!prev || cur[base + y] != prev[base + y])) {
                any = 1;
                break;
            }
        }
        if (!any) continue;
        pp.n = 0u;
        page_start = total;
        total = pg_emit(out, cap, total, (uint8_t)p);
        groups++;
        /* Two visible segments per 256 B page: 0..119 and 128..247. */
        for (y = 0u; y < 2u; y++) {
            uint32_t start = y == 0u ? 0u : 128u;
            uint32_t end = start + 120u;
            uint32_t i = start;

            while (i < end) {
                uint32_t rs, len, pos, rem, q;

                while (i < end &&
                       (prev && cur[base + i] == prev[base + i]))
                    i++;
                if (i >= end) break;
                rs = i;
                while (i < end &&
                       (!prev || cur[base + i] != prev[base + i]))
                    i++;
                len = i - rs;
                if (len >= WPU_GFX_PG_RUN_MIN) {
                    pg_pairs_flush(&pp, out, cap, &total);
                    pos = rs;
                    rem = len;
                    while (rem >= WPU_GFX_PG_RUN_MIN) {
                        uint32_t k = rem > WPU_GFX_PG_MAX_RUN
                                         ? WPU_GFX_PG_MAX_RUN : rem;
                        total = pg_emit(out, cap, total, (uint8_t)k);
                        total = pg_emit(out, cap, total, (uint8_t)pos);
                        for (q = 0u; q < k; q++)
                            total = pg_emit(out, cap, total,
                                            cur[base + pos + q]);
                        pos += k;
                        rem -= k;
                    }
                    while (rem > 0u) {
                        pg_pairs_add(&pp, (uint8_t)pos, cur[base + pos],
                                     out, cap, &total);
                        pos++;
                        rem--;
                    }
                } else {
                    for (q = 0u; q < len; q++)
                        pg_pairs_add(&pp, (uint8_t)(rs + q),
                                     cur[base + rs + q], out, cap, &total);
                }
            }
        }
        pg_pairs_flush(&pp, out, cap, &total);
        total = pg_emit(out, cap, total, 0x00u);
        if (total - page_start > WPU_GFX_PG_PAGE_BYTES)
            total = pg_emit_full_page(out, cap, page_start, (uint8_t)p, cur);
    }
    if (groups == 0u) {
        if (needed) *needed = 0u;
        return 0u;
    }
    total = pg_emit(out, cap, total, 0x80u);
    if (needed) *needed = total;
    if (!out || total > cap) return 0u;
    return total;
}

size_t wpu_gfx_emit_full_hgr_pg(const uint8_t *cur, uint8_t *out, size_t cap,
                                size_t *needed) {
    return wpu_gfx_diff_hgr_pg(cur, NULL, out, cap, needed);
}

int wpu_gfx_apply_hgr_pg(uint8_t *dst, const uint8_t *stream, size_t len) {
    size_t i = 0u;
    int saw_eof = 0;

    if (!dst || (!stream && len != 0u)) return -1;
    while (i < len) {
        uint8_t hdr = stream[i++];
        size_t base;
        if ((hdr & 0x80u) != 0u) {
            saw_eof = 1;
            break;
        }
        if ((hdr & 0x60u) != 0u) return -1;
        base = (size_t)(hdr & 0x1Fu) * 256u;
        for (;;) {
            uint8_t cmd;
            if (i >= len) return -1;
            cmd = stream[i++];
            if (cmd == 0x00u) break;
            if (cmd >= 0x01u && cmd <= WPU_GFX_PG_MAX_RUN) {
                uint32_t k = cmd, y, t;
                if (i >= len) return -1;
                y = stream[i++];
                if (y + k > 256u) return -1;
                for (t = 0u; t < k; t++)
                    if (!pg_visible_y(y + t)) return -1;
                if (i + k > len) return -1;
                memcpy(dst + base + y, stream + i, k);
                i += k;
            } else if (cmd >= 0x81u &&
                       cmd <= (uint8_t)(0x80u | WPU_GFX_PG_MAX_PAIRS)) {
                uint32_t n = cmd & 0x7Fu, t;
                if (i + (size_t)n * 2u > len) return -1;
                for (t = 0u; t < n; t++) {
                    uint32_t y = stream[i + t * 2u];
                    if (!pg_visible_y(y)) return -1;
                }
                for (t = 0u; t < n; t++) {
                    uint32_t y = stream[i + t * 2u];
                    dst[base + y] = stream[i + t * 2u + 1u];
                }
                i += (size_t)n * 2u;
            } else {
                return -1;
            }
        }
    }
    return saw_eof ? 0 : -1;
}

void wpu_gfx_invalidate_page(wpu_gfx_ctx_t *ctx, uint8_t page) {
    if (!ctx || page >= WPU_GFX_HGR_PAGES) return;
    memset(ctx->hgr_shadow[page], 0, WPU_GFX_HGR_BYTES);
    ctx->hgr_shadow_valid[page] = 0;
    if (ctx->pending_valid && ctx->pending_page == page) {
        ctx->pending_valid = 0;
        ctx->pending_page = 0;
        ctx->pending_seq = 0;
    }
}

void wpu_gfx_invalidate_all(wpu_gfx_ctx_t *ctx) {
    if (!ctx) return;
    wpu_gfx_invalidate_page(ctx, 0);
    wpu_gfx_invalidate_page(ctx, 1);
    ctx->pending_valid = 0;
    ctx->pending_page = 0;
    ctx->pending_seq = 0;
    ctx->hgr_dst_page = 0;
}

wpu_gfx_status_t wpu_gfx_set_span_mode(wpu_gfx_ctx_t *ctx, uint8_t merge_gap,
                                       int whole_row) {
    if (!ctx || merge_gap > WPU_GFX_SPAN_GAP_MAX) return WPU_GFX_ERR_PARAM;
    ctx->span_merge_gap = merge_gap;
    ctx->span_whole_row = (uint8_t)(whole_row ? 1u : 0u);
    return WPU_GFX_OK;
}

void wpu_gfx_get_span_mode(const wpu_gfx_ctx_t *ctx, uint8_t *merge_gap,
                           int *whole_row) {
    if (!ctx) return;
    if (merge_gap) *merge_gap = ctx->span_merge_gap;
    if (whole_row) *whole_row = ctx->span_whole_row ? 1 : 0;
}
int wpu_gfx_apply_spans(uint8_t *dst, size_t len, uint32_t row_bytes,
                        const uint8_t *spans, size_t spans_len) {
    size_t i = 0;
    if (!dst || !spans || !span_geom_valid(len, row_bytes)) return -1;
    while (i < spans_len) {
        uint32_t row, boff, slen; size_t off;
        if (i + WPU_GFX_SPAN_HDR > spans_len) return -1;
        row = spans[i] | ((uint32_t)spans[i+1] << 8);
        boff = spans[i+2]; slen = spans[i+3];
        if (slen == 0 || boff + slen > row_bytes) return -1;
        off = (size_t)row * row_bytes + boff;
        if (off + slen > len || i + WPU_GFX_SPAN_HDR + slen > spans_len) return -1;
        memcpy(dst + off, spans + i + WPU_GFX_SPAN_HDR, slen);
        i += WPU_GFX_SPAN_HDR + slen;
    }
    return 0;
}

int wpu_gfx_has_pending(const wpu_gfx_ctx_t *ctx) {
    return ctx != NULL && ctx->pending_valid != 0u;
}

void wpu_gfx_abort_pending(wpu_gfx_ctx_t *ctx) {
    uint8_t page;
    if (!ctx || !ctx->pending_valid) return;
    page = ctx->pending_page;
    wpu_gfx_invalidate_page(ctx, page);
    ctx->pending_valid = 0;
    ctx->pending_page = 0;
    ctx->pending_seq = 0;
}

wpu_gfx_status_t wpu_gfx_commit_pending(wpu_gfx_ctx_t *ctx, uint8_t page,
                                        uint32_t seq) {
    if (!ctx || page >= WPU_GFX_HGR_PAGES) return WPU_GFX_ERR_PARAM;
    if (!ctx->pending_valid) return WPU_GFX_ERR_STALE;
    if (ctx->pending_page != page) return WPU_GFX_ERR_STALE;
    if (seq != 0u && seq != ctx->pending_seq) return WPU_GFX_ERR_STALE;
    memcpy(ctx->hgr_shadow[page], ctx->hgr_cur, WPU_GFX_HGR_BYTES);
    ctx->hgr_shadow_valid[page] = 1;
    memcpy(ctx->dlo_prev, ctx->dlo_cur, WPU_GFX_DLORES_BYTES);
    ctx->frames++;
    ctx->pending_valid = 0;
    ctx->pending_page = 0;
    ctx->pending_seq = 0;
    return WPU_GFX_OK;
}

size_t wpu_gfx_flush_page_mode(wpu_gfx_ctx_t *ctx, wpu_gfx_hal_t *hal,
                               uint8_t page, uint8_t wire_mode,
                               uint8_t *span_out, size_t cap, size_t *needed) {
    size_t n, req = 0;
    uint32_t next_seq;
    if (!ctx || page >= WPU_GFX_HGR_PAGES ||
        (wire_mode != WPU_GFX_WIRE_V1 && wire_mode != WPU_GFX_WIRE_PG)) {
        if (needed) *needed = 0;
        return 0;
    }
    wpu_gfx_encode_hgr(ctx, ctx->hgr_cur);
    /* A new flush supersedes any prior uncommitted batch fail-closed:
     * invalidate that pending page's shadow before diffing the new one. */
    if (ctx->pending_valid) {
        uint8_t old_page = ctx->pending_page;
        wpu_gfx_invalidate_page(ctx, old_page);
    }
    if (wire_mode == WPU_GFX_WIRE_PG) {
        if (!ctx->hgr_shadow_valid[page])
            n = wpu_gfx_emit_full_hgr_pg(ctx->hgr_cur, span_out, cap, &req);
        else
            n = wpu_gfx_diff_hgr_pg(ctx->hgr_cur, ctx->hgr_shadow[page],
                                    span_out, cap, &req);
        if (req > WPU_GFX_PG_FULL_WIRE_BYTES ||
            (n == 0u && req > cap))
            n = wpu_gfx_emit_full_hgr_pg(ctx->hgr_cur, span_out, cap, &req);
    } else if (!ctx->hgr_shadow_valid[page]) {
        n = wpu_gfx_diff_hgr_scanlines(ctx->hgr_cur, NULL,
                                       ctx->span_merge_gap,
                                       ctx->span_whole_row,
                                       span_out, cap, &req);
    } else {
        n = wpu_gfx_diff_hgr_scanlines(ctx->hgr_cur, ctx->hgr_shadow[page],
                                       ctx->span_merge_gap,
                                       ctx->span_whole_row,
                                       span_out, cap, &req);
    }
    wpu_gfx_encode_dlo(ctx, ctx->dlo_cur);
    if (needed) *needed = req;
    if (!n) return 0;
    next_seq = ctx->seq + 1u;
    if (next_seq == 0u) next_seq = 1u;
    if (hal && hal->submit) {
        if (hal->submit(hal, span_out, n, next_seq) != WPU_GFX_SUBMIT_OK) {
            /* BUSY/ERR: batch was not accepted; leave shadow/valid/dlo_prev/
             * seq/frames/pending unchanged so retry re-emits cleanly. */
            return 0;
        }
    }
    ctx->seq = next_seq;
    ctx->pending_valid = 1;
    ctx->pending_page = page;
    ctx->pending_seq = next_seq;
    return n;
}

size_t wpu_gfx_flush_page(wpu_gfx_ctx_t *ctx, wpu_gfx_hal_t *hal, uint8_t page,
                          uint8_t *span_out, size_t cap, size_t *needed) {
    return wpu_gfx_flush_page_mode(ctx, hal, page, WPU_GFX_WIRE_V1,
                                   span_out, cap, needed);
}

size_t wpu_gfx_flush(wpu_gfx_ctx_t *ctx, wpu_gfx_hal_t *hal,
                     uint8_t *span_out, size_t cap, size_t *needed) {
    size_t n, req = 0;
    uint8_t page;
    if (!ctx) { if (needed) *needed = 0; return 0; }
    page = (uint8_t)(ctx->hgr_dst_page & 1u);
    n = wpu_gfx_flush_page(ctx, hal, page, span_out, cap, &req);
    if (needed) *needed = req;
    /* A2-4305: only advance alternation when a batch was actually staged.
     * Unchanged frames (n==0 && req==0) and failed flushes never flip. */
    if (n > 0) ctx->hgr_dst_page = (uint8_t)(page ^ 1u);
    return n;
}

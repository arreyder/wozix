/* wpu_geom_mod.h -- dynamically loaded wpu_mod_v1 3D geometry module
 * builder (A2-4098, gh#93 Lane B / gh#17), module_id 0xA2C3.
 *
 * Implements exactly the request/response ABI documented in
 * wpu_geom_ref.h using ONLY the frozen 0x00..0x1A opcodes (no ROT).
 * One-shot EXEC: per-frame bus input is the 12-byte header for a
 * module-resident mesh (canonical meshes and the 256-entry sin LUT are
 * PUSH/STORE32 immediates in the code image, re-materialized into the
 * zeroed arena each frame), or 12 + 3N bytes for inline vertices.
 * Output is N*4 bytes at arena[0..]; CAP_OUT_LEN makes the RET value the
 * published output length (0 = rejected request).
 *
 * Signed fixed point on an unsigned VM:
 *   asr7(v)  = ((v + 2^31) >> 7) - 2^24          (exact floor, == C >> 7)
 *   sdiv(n,d)= m = -(n >> 31); ((|n| / d) ^ m) - m (C truncation, d > 0)
 *   slt(a,b) = (a ^ 2^31) < (b ^ 2^31)
 *   sext8(b) = (b ^ 0x80) - 0x80
 *
 * Arena (mem_ceiling 4096): 0..255 request/response, 512.. scalar vars,
 * 1024..1279 sin LUT, 2048..2239 vertex buffer (int8 x,y,z).
 * Zero dynamic allocation; host-side image builder only.
 */
#ifndef WPU_GEOM_MOD_H
#define WPU_GEOM_MOD_H

#include <stddef.h>
#include <stdint.h>

#include "wpu_geom_ref.h"
#include "wpu_mod.h"

#define WPU_GEOM_MODULE_ID 0xA2C3u
#define WPU_GEOM_MEM_CEILING 4096u
#define WPU_GEOM_STACK_CEILING 16u
#define WPU_GEOM_FUEL_BUDGET WPU_FUEL_MAX
#define WPU_GEOM_MOD_MAX 4208u
#define WPU_GEOM_IMPORT_COUNT 1u
#define WPU_GEOM_OFF_SIN 1024u
#define WPU_GEOM_OFF_VERT 2048u
#define WPU_GEOM_OFF_VAR 512u

enum {
    GV_INLEN, GV_MESH, GV_AX, GV_AY, GV_AZ, GV_VPW, GV_VPH, GV_ASX, GV_ASY,
    GV_NIN, GV_N, GV_J, GV_NB, GV_CX, GV_SX, GV_CY, GV_SY, GV_CZ, GV_SZ,
    GV_HW, GV_HH, GV_KX, GV_KXD, GV_KY, GV_KYD, GV_I, GV_P, GV_X, GV_Y, GV_Z,
    GV_YY, GV_ZZ, GV_XX, GV_RX, GV_RY, GV_RZ, GV_DEP, GV_FL, GV_PX, GV_PY,
    GV_D, GV_T, GV_M, GV_O, GV_COUNT
};

#define GM_LBL_MAX 64
#define GM_FIX_MAX 256

typedef struct {
    uint8_t code[WPU_CODE_MAX];
    uint32_t len;
    int32_t label[GM_LBL_MAX];
    uint32_t nlabel;
    struct { uint32_t at, label; } fix[GM_FIX_MAX];
    uint32_t nfix;
    int err;
} wpu_geom_em_t;

static inline void gm_put8(wpu_geom_em_t *e, uint8_t v)
{
    if (e->len >= WPU_CODE_MAX) { e->err = 1; return; }
    e->code[e->len++] = v;
}
static inline void gm_put32(wpu_geom_em_t *e, uint32_t v)
{
    gm_put8(e, (uint8_t)v); gm_put8(e, (uint8_t)(v >> 8));
    gm_put8(e, (uint8_t)(v >> 16)); gm_put8(e, (uint8_t)(v >> 24));
}
static inline void gm_op(wpu_geom_em_t *e, uint8_t op) { gm_put8(e, op); }
static inline void gm_push(wpu_geom_em_t *e, uint32_t v)
{
    gm_put8(e, WPU_OP_PUSH); gm_put32(e, v);
}
static inline uint32_t gm_new(wpu_geom_em_t *e)
{
    if (e->nlabel >= GM_LBL_MAX) { e->err = 1; return 0; }
    e->label[e->nlabel] = -1;
    return e->nlabel++;
}
static inline void gm_bind(wpu_geom_em_t *e, uint32_t l)
{
    if (l < GM_LBL_MAX) e->label[l] = (int32_t)e->len;
}
static inline void gm_jump(wpu_geom_em_t *e, uint8_t op, uint32_t l)
{
    gm_put8(e, op);
    if (e->nfix >= GM_FIX_MAX) { e->err = 1; return; }
    e->fix[e->nfix].at = e->len;
    e->fix[e->nfix].label = l;
    e->nfix++;
    gm_put32(e, 0u);
}
#define GM_VA(v) (WPU_GEOM_OFF_VAR + 4u * (uint32_t)(v))
static inline void gm_ld(wpu_geom_em_t *e, uint32_t v)
{
    gm_push(e, GM_VA(v)); gm_op(e, WPU_OP_LOAD32);
}
static inline void gm_st(wpu_geom_em_t *e, uint32_t v)
{
    gm_push(e, GM_VA(v)); gm_op(e, WPU_OP_STORE32);
}
static inline void gm_setk(wpu_geom_em_t *e, uint32_t v, uint32_t k)
{
    gm_push(e, k); gm_st(e, v);
}
static inline void gm_ldb(wpu_geom_em_t *e, uint32_t addr)
{
    gm_push(e, addr); gm_op(e, WPU_OP_LOAD8);
}
static inline void gm_sext8(wpu_geom_em_t *e)
{
    gm_push(e, 0x80u); gm_op(e, WPU_OP_XOR);
    gm_push(e, 0x80u); gm_op(e, WPU_OP_SUB);
}
static inline void gm_asr7(wpu_geom_em_t *e)
{
    gm_push(e, 0x80000000u); gm_op(e, WPU_OP_ADD);
    gm_push(e, 7u); gm_op(e, WPU_OP_SHR);
    gm_push(e, 0x01000000u); gm_op(e, WPU_OP_SUB);
}
/* stack: a b -> (a <s b) */
static inline void gm_slt(wpu_geom_em_t *e)
{
    gm_push(e, 0x80000000u); gm_op(e, WPU_OP_XOR);
    gm_op(e, WPU_OP_SWAP);
    gm_push(e, 0x80000000u); gm_op(e, WPU_OP_XOR);
    gm_op(e, WPU_OP_SWAP);
    gm_op(e, WPU_OP_LT);
}
/* stack: n -> trunc(n / var D), D > 0 (signed n). */
static inline void gm_sdiv_d(wpu_geom_em_t *e)
{
    gm_op(e, WPU_OP_DUP); gm_st(e, GV_T);
    gm_push(e, 31u); gm_op(e, WPU_OP_SHR);
    gm_push(e, 0u); gm_op(e, WPU_OP_SWAP); gm_op(e, WPU_OP_SUB);
    gm_st(e, GV_M);
    gm_ld(e, GV_T); gm_ld(e, GV_M); gm_op(e, WPU_OP_XOR);
    gm_ld(e, GV_M); gm_op(e, WPU_OP_SUB);
    gm_ld(e, GV_D); gm_op(e, WPU_OP_DIV);
    gm_ld(e, GV_M); gm_op(e, WPU_OP_XOR);
    gm_ld(e, GV_M); gm_op(e, WPU_OP_SUB);
}
/* var <- a*b + s*c*d style: emit  ld a, ld b, MUL, ld c, ld d, MUL, op */
static inline void gm_mac(wpu_geom_em_t *e, uint32_t a, uint32_t b,
                          uint32_t c, uint32_t d, uint8_t op)
{
    gm_ld(e, a); gm_ld(e, b); gm_op(e, WPU_OP_MUL);
    gm_ld(e, c); gm_ld(e, d); gm_op(e, WPU_OP_MUL);
    gm_op(e, op);
    gm_asr7(e);
}
/* Fail-closed branch: if top-of-stack != 0 goto fail. */
static inline void gm_failif(wpu_geom_em_t *e, uint32_t fail)
{
    gm_jump(e, WPU_OP_JNZ, fail);
}
/* Write `n` bytes as STORE32 words at arena addr (zero padded). */
static inline void gm_blob(wpu_geom_em_t *e, const uint8_t *p, uint32_t n,
                           uint32_t addr)
{
    uint32_t i;
    for (i = 0; i < n; i += 4u) {
        uint32_t w = 0, k;
        for (k = 0; k < 4u && i + k < n; k++)
            w |= (uint32_t)p[i + k] << (8u * k);
        gm_push(e, w); gm_push(e, addr + i); gm_op(e, WPU_OP_STORE32);
    }
}
/* sin/cos of angle var A into var OUT. */
static inline void gm_trig(wpu_geom_em_t *e, uint32_t a, int cosine,
                           uint32_t out)
{
    gm_ld(e, a);
    if (cosine) {
        gm_push(e, 64u); gm_op(e, WPU_OP_ADD);
        gm_push(e, 255u); gm_op(e, WPU_OP_AND);
    }
    gm_push(e, WPU_GEOM_OFF_SIN); gm_op(e, WPU_OP_ADD);
    gm_op(e, WPU_OP_LOAD8); gm_sext8(e); gm_st(e, out);
}
/* Clamp var V into [0, var LIM - 1]; ORs `bit` into FL when clamped. */
static inline void gm_clamp(wpu_geom_em_t *e, uint32_t v, uint32_t lim,
                            uint32_t bit)
{
    uint32_t l1 = gm_new(e), l2 = gm_new(e);
    gm_ld(e, v); gm_push(e, 0u); gm_slt(e);
    gm_jump(e, WPU_OP_JZ, l1);
    gm_setk(e, v, 0u);
    gm_ld(e, GV_FL); gm_push(e, bit); gm_op(e, WPU_OP_OR); gm_st(e, GV_FL);
    gm_bind(e, l1);
    gm_ld(e, lim); gm_push(e, 1u); gm_op(e, WPU_OP_SUB); gm_ld(e, v);
    gm_slt(e); /* lim-1 < v */
    gm_jump(e, WPU_OP_JZ, l2);
    gm_ld(e, lim); gm_push(e, 1u); gm_op(e, WPU_OP_SUB); gm_st(e, v);
    gm_ld(e, GV_FL); gm_push(e, bit); gm_op(e, WPU_OP_OR); gm_st(e, GV_FL);
    gm_bind(e, l2);
}

static inline void gm_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* Build the geometry module image. fuel_budget 0 selects the default
 * (tests pass a tiny budget to prove fail-closed fuel exhaustion).
 * Returns total image bytes, or 0 on failure. */
static inline uint32_t wpu_geom_build(uint8_t *out, size_t out_cap,
                                      uint32_t fuel_budget)
{
    static wpu_geom_em_t e; /* large; not reentrant (host builder) */
    uint32_t i, code_off, total, caps = WPU_CAP_INPUT_LEN | WPU_CAP_OUT_LEN;
    uint32_t fail, l_inline, l_mesh, l_have, l_copy, l_copydone, l_loop,
        l_done, l_dep, l_dc2, l_dc0, l_dcst, l_m[WPU_GEOM_MESH_COUNT];
    uint8_t vb[WPU_GEOM_MAX_VERTS * 3u];

    if (out == NULL)
        return 0u;
    if (fuel_budget == 0u)
        fuel_budget = WPU_GEOM_FUEL_BUDGET;
    e.len = 0u; e.nlabel = 0u; e.nfix = 0u; e.err = 0;
    fail = gm_new(&e); l_inline = gm_new(&e); l_mesh = gm_new(&e);
    l_have = gm_new(&e); l_copy = gm_new(&e); l_copydone = gm_new(&e);
    l_loop = gm_new(&e); l_done = gm_new(&e); l_dep = gm_new(&e);
    l_dc2 = gm_new(&e); l_dc0 = gm_new(&e); l_dcst = gm_new(&e);
    for (i = 0; i < WPU_GEOM_MESH_COUNT; i++)
        l_m[i] = gm_new(&e);

    /* ---- request decode + validation (fail closed) ---- */
    gm_op(&e, WPU_OP_CALL_HOST); gm_put32(&e, WPU_HOST_INPUT_LEN);
    gm_st(&e, GV_INLEN);
    gm_ld(&e, GV_INLEN); gm_push(&e, WPU_GEOM_REQ_BYTES); gm_op(&e, WPU_OP_LT);
    gm_failif(&e, fail);
    gm_ldb(&e, 0); gm_st(&e, GV_MESH);
    gm_ldb(&e, 1); gm_st(&e, GV_AX);
    gm_ldb(&e, 2); gm_st(&e, GV_AY);
    gm_ldb(&e, 3); gm_st(&e, GV_AZ);
    gm_ldb(&e, 4); gm_ldb(&e, 5); gm_push(&e, 8u); gm_op(&e, WPU_OP_SHL);
    gm_op(&e, WPU_OP_OR); gm_st(&e, GV_VPW);
    gm_ldb(&e, 6); gm_st(&e, GV_VPH);
    gm_ldb(&e, 7); gm_st(&e, GV_ASX);
    gm_ldb(&e, 8); gm_st(&e, GV_ASY);
    gm_ldb(&e, 9); gm_st(&e, GV_NIN);
    gm_ldb(&e, 10); gm_push(&e, 1u); gm_op(&e, WPU_OP_EQ);
    gm_jump(&e, WPU_OP_JZ, fail);
    gm_ldb(&e, 11); gm_failif(&e, fail);
    /* aspect 0 -> 1 via asx + (asx == 0) */
    gm_ld(&e, GV_ASX); gm_op(&e, WPU_OP_DUP); gm_push(&e, 0u);
    gm_op(&e, WPU_OP_EQ); gm_op(&e, WPU_OP_ADD); gm_st(&e, GV_ASX);
    gm_ld(&e, GV_ASY); gm_op(&e, WPU_OP_DUP); gm_push(&e, 0u);
    gm_op(&e, WPU_OP_EQ); gm_op(&e, WPU_OP_ADD); gm_st(&e, GV_ASY);
    gm_ld(&e, GV_ASX); gm_push(&e, WPU_GEOM_MAX_ASPECT); gm_op(&e, WPU_OP_GT);
    gm_failif(&e, fail);
    gm_ld(&e, GV_ASY); gm_push(&e, WPU_GEOM_MAX_ASPECT); gm_op(&e, WPU_OP_GT);
    gm_failif(&e, fail);
    gm_ld(&e, GV_VPW); gm_jump(&e, WPU_OP_JZ, fail);
    gm_ld(&e, GV_VPW); gm_push(&e, WPU_GEOM_MAX_VPW); gm_op(&e, WPU_OP_GT);
    gm_failif(&e, fail);
    gm_ld(&e, GV_VPH); gm_jump(&e, WPU_OP_JZ, fail);
    gm_ld(&e, GV_VPH); gm_push(&e, WPU_GEOM_MAX_VPH); gm_op(&e, WPU_OP_GT);
    gm_failif(&e, fail);
    gm_ld(&e, GV_MESH); gm_push(&e, WPU_GEOM_MESH_INLINE); gm_op(&e, WPU_OP_EQ);
    gm_jump(&e, WPU_OP_JNZ, l_inline);

    /* ---- module-resident mesh: 12-byte request only ---- */
    gm_bind(&e, l_mesh);
    gm_ld(&e, GV_NIN); gm_failif(&e, fail);
    gm_ld(&e, GV_INLEN); gm_push(&e, WPU_GEOM_REQ_BYTES); gm_op(&e, WPU_OP_EQ);
    gm_jump(&e, WPU_OP_JZ, fail);
    for (i = 0; i < WPU_GEOM_MESH_COUNT; i++) {
        gm_ld(&e, GV_MESH); gm_push(&e, i); gm_op(&e, WPU_OP_EQ);
        gm_jump(&e, WPU_OP_JNZ, l_m[i]);
    }
    gm_jump(&e, WPU_OP_JMP, fail);
    for (i = 0; i < WPU_GEOM_MESH_COUNT; i++) {
        const wpu_geom_mesh_t *m = &wpu_geom_meshes[i];
        uint32_t k;
        gm_bind(&e, l_m[i]);
        for (k = 0; k < 3u * m->nv; k++)
            vb[k] = (uint8_t)m->v[k / 3u][k % 3u];
        gm_blob(&e, vb, 3u * m->nv, WPU_GEOM_OFF_VERT);
        gm_setk(&e, GV_N, m->nv);
        gm_jump(&e, WPU_OP_JMP, l_have);
    }

    /* ---- inline vertices: 12 + 3N bytes, copied to the vertex buffer ---- */
    gm_bind(&e, l_inline);
    gm_ld(&e, GV_NIN); gm_jump(&e, WPU_OP_JZ, fail);
    gm_ld(&e, GV_NIN); gm_push(&e, WPU_GEOM_MAX_VERTS); gm_op(&e, WPU_OP_GT);
    gm_failif(&e, fail);
    gm_ld(&e, GV_NIN); gm_push(&e, 3u); gm_op(&e, WPU_OP_MUL);
    gm_op(&e, WPU_OP_DUP); gm_st(&e, GV_NB);
    gm_push(&e, WPU_GEOM_REQ_BYTES); gm_op(&e, WPU_OP_ADD);
    gm_ld(&e, GV_INLEN); gm_op(&e, WPU_OP_EQ);
    gm_jump(&e, WPU_OP_JZ, fail);
    gm_setk(&e, GV_J, 0u);
    gm_bind(&e, l_copy);
    gm_ld(&e, GV_J); gm_ld(&e, GV_NB); gm_op(&e, WPU_OP_EQ);
    gm_jump(&e, WPU_OP_JNZ, l_copydone);
    gm_ld(&e, GV_J); gm_push(&e, WPU_GEOM_REQ_BYTES); gm_op(&e, WPU_OP_ADD);
    gm_op(&e, WPU_OP_LOAD8);
    gm_ld(&e, GV_J); gm_push(&e, WPU_GEOM_OFF_VERT); gm_op(&e, WPU_OP_ADD);
    gm_op(&e, WPU_OP_STORE8);
    gm_ld(&e, GV_J); gm_push(&e, 1u); gm_op(&e, WPU_OP_ADD); gm_st(&e, GV_J);
    gm_jump(&e, WPU_OP_JMP, l_copy);
    gm_bind(&e, l_copydone);
    gm_ld(&e, GV_NIN); gm_st(&e, GV_N);

    /* ---- per-frame setup: sin LUT, trig, projection constants ---- */
    gm_bind(&e, l_have);
    gm_blob(&e, (const uint8_t *)wpu_geom_sin256, 256u, WPU_GEOM_OFF_SIN);
    gm_trig(&e, GV_AX, 1, GV_CX); gm_trig(&e, GV_AX, 0, GV_SX);
    gm_trig(&e, GV_AY, 1, GV_CY); gm_trig(&e, GV_AY, 0, GV_SY);
    gm_trig(&e, GV_AZ, 1, GV_CZ); gm_trig(&e, GV_AZ, 0, GV_SZ);
    gm_ld(&e, GV_VPW); gm_push(&e, 1u); gm_op(&e, WPU_OP_SHR); gm_st(&e, GV_HW);
    /* hh = vph/2, minus 1 on the legacy 80x24 1:1 fast path (wozcube
     * centres y at 11 there, not 24/2 = 12). */
    gm_ld(&e, GV_VPH); gm_push(&e, 1u); gm_op(&e, WPU_OP_SHR);
    gm_ld(&e, GV_VPW); gm_push(&e, 80u); gm_op(&e, WPU_OP_EQ);
    gm_ld(&e, GV_VPH); gm_push(&e, 24u); gm_op(&e, WPU_OP_EQ);
    gm_op(&e, WPU_OP_AND);
    gm_ld(&e, GV_ASX); gm_push(&e, 1u); gm_op(&e, WPU_OP_EQ);
    gm_op(&e, WPU_OP_AND);
    gm_ld(&e, GV_ASY); gm_push(&e, 1u); gm_op(&e, WPU_OP_EQ);
    gm_op(&e, WPU_OP_AND);
    gm_op(&e, WPU_OP_SUB); gm_st(&e, GV_HH);
    gm_ld(&e, GV_VPW); gm_push(&e, 72u); gm_op(&e, WPU_OP_MUL);
    gm_ld(&e, GV_ASX); gm_op(&e, WPU_OP_MUL); gm_st(&e, GV_KX);
    gm_ld(&e, GV_ASY); gm_push(&e, 80u); gm_op(&e, WPU_OP_MUL); gm_st(&e, GV_KXD);
    gm_ld(&e, GV_VPH); gm_push(&e, 36u); gm_op(&e, WPU_OP_MUL);
    gm_ld(&e, GV_ASY); gm_op(&e, WPU_OP_MUL); gm_st(&e, GV_KY);
    gm_ld(&e, GV_ASX); gm_push(&e, 24u); gm_op(&e, WPU_OP_MUL); gm_st(&e, GV_KYD);
    gm_setk(&e, GV_I, 0u);

    /* ---- per-vertex loop ---- */
    gm_bind(&e, l_loop);
    gm_ld(&e, GV_I); gm_ld(&e, GV_N); gm_op(&e, WPU_OP_EQ);
    gm_jump(&e, WPU_OP_JNZ, l_done);
    gm_ld(&e, GV_I); gm_push(&e, 3u); gm_op(&e, WPU_OP_MUL);
    gm_push(&e, WPU_GEOM_OFF_VERT); gm_op(&e, WPU_OP_ADD); gm_st(&e, GV_P);
    gm_ld(&e, GV_P); gm_op(&e, WPU_OP_LOAD8); gm_sext8(&e); gm_st(&e, GV_X);
    gm_ld(&e, GV_P); gm_push(&e, 1u); gm_op(&e, WPU_OP_ADD);
    gm_op(&e, WPU_OP_LOAD8); gm_sext8(&e); gm_st(&e, GV_Y);
    gm_ld(&e, GV_P); gm_push(&e, 2u); gm_op(&e, WPU_OP_ADD);
    gm_op(&e, WPU_OP_LOAD8); gm_sext8(&e); gm_st(&e, GV_Z);
    gm_mac(&e, GV_Y, GV_CX, GV_Z, GV_SX, WPU_OP_SUB); gm_st(&e, GV_YY);
    gm_mac(&e, GV_Y, GV_SX, GV_Z, GV_CX, WPU_OP_ADD); gm_st(&e, GV_ZZ);
    gm_mac(&e, GV_X, GV_CY, GV_ZZ, GV_SY, WPU_OP_ADD); gm_st(&e, GV_XX);
    gm_mac(&e, GV_ZZ, GV_CY, GV_X, GV_SY, WPU_OP_SUB); gm_st(&e, GV_RZ);
    gm_mac(&e, GV_XX, GV_CZ, GV_YY, GV_SZ, WPU_OP_SUB); gm_st(&e, GV_RX);
    gm_mac(&e, GV_XX, GV_SZ, GV_YY, GV_CZ, WPU_OP_ADD); gm_st(&e, GV_RY);
    /* depth = 180 + rz, clamp >= 40 */
    gm_setk(&e, GV_FL, 0u);
    gm_ld(&e, GV_RZ); gm_push(&e, 180u); gm_op(&e, WPU_OP_ADD);
    gm_st(&e, GV_DEP);
    gm_ld(&e, GV_DEP); gm_push(&e, 40u); gm_slt(&e);
    gm_jump(&e, WPU_OP_JZ, l_dep);
    gm_setk(&e, GV_DEP, 40u); gm_setk(&e, GV_FL, 16u);
    gm_bind(&e, l_dep);
    /* px = hw + trunc(rx*kx / (dep*kxd)) */
    gm_ld(&e, GV_DEP); gm_ld(&e, GV_KXD); gm_op(&e, WPU_OP_MUL); gm_st(&e, GV_D);
    gm_ld(&e, GV_RX); gm_ld(&e, GV_KX); gm_op(&e, WPU_OP_MUL); gm_sdiv_d(&e);
    gm_ld(&e, GV_HW); gm_op(&e, WPU_OP_ADD); gm_st(&e, GV_PX);
    gm_ld(&e, GV_DEP); gm_ld(&e, GV_KYD); gm_op(&e, WPU_OP_MUL); gm_st(&e, GV_D);
    gm_ld(&e, GV_RY); gm_ld(&e, GV_KY); gm_op(&e, WPU_OP_MUL); gm_sdiv_d(&e);
    gm_ld(&e, GV_HH); gm_op(&e, WPU_OP_ADD); gm_st(&e, GV_PY);
    gm_clamp(&e, GV_PX, GV_VPW, 4u);
    gm_clamp(&e, GV_PY, GV_VPH, 8u);
    /* output record at O = 4*I */
    gm_ld(&e, GV_I); gm_push(&e, 2u); gm_op(&e, WPU_OP_SHL); gm_st(&e, GV_O);
    gm_ld(&e, GV_PX); gm_ld(&e, GV_O); gm_op(&e, WPU_OP_STORE8);
    gm_ld(&e, GV_PY); gm_ld(&e, GV_O); gm_push(&e, 1u); gm_op(&e, WPU_OP_ADD);
    gm_op(&e, WPU_OP_STORE8);
    gm_push(&e, 15u); gm_ld(&e, GV_RZ); gm_slt(&e);
    gm_jump(&e, WPU_OP_JNZ, l_dc2);
    gm_ld(&e, GV_RZ); gm_push(&e, (uint32_t)-15); gm_slt(&e);
    gm_jump(&e, WPU_OP_JNZ, l_dc0);
    gm_push(&e, 1u); gm_jump(&e, WPU_OP_JMP, l_dcst);
    gm_bind(&e, l_dc2); gm_push(&e, 2u); gm_jump(&e, WPU_OP_JMP, l_dcst);
    gm_bind(&e, l_dc0); gm_push(&e, 0u);
    gm_bind(&e, l_dcst);
    gm_ld(&e, GV_O); gm_push(&e, 2u); gm_op(&e, WPU_OP_ADD);
    gm_op(&e, WPU_OP_STORE8);
    gm_ld(&e, GV_FL); gm_ld(&e, GV_PX); gm_push(&e, 8u); gm_op(&e, WPU_OP_SHR);
    gm_op(&e, WPU_OP_OR);
    gm_ld(&e, GV_O); gm_push(&e, 3u); gm_op(&e, WPU_OP_ADD);
    gm_op(&e, WPU_OP_STORE8);
    gm_ld(&e, GV_I); gm_push(&e, 1u); gm_op(&e, WPU_OP_ADD); gm_st(&e, GV_I);
    gm_jump(&e, WPU_OP_JMP, l_loop);

    gm_bind(&e, l_done);
    gm_ld(&e, GV_N); gm_push(&e, 4u); gm_op(&e, WPU_OP_MUL);
    gm_op(&e, WPU_OP_RET);
    gm_bind(&e, fail);
    gm_push(&e, 0u); gm_op(&e, WPU_OP_RET);

    if (e.err)
        return 0u;
    for (i = 0; i < e.nfix; i++) {
        uint32_t l = e.fix[i].label;
        if (l >= e.nlabel || e.label[l] < 0)
            return 0u;
        gm_wr32(e.code + e.fix[i].at, (uint32_t)e.label[l]);
    }
    code_off = WPU_HEADER_LEN + WPU_GEOM_IMPORT_COUNT * WPU_IMPORT_LEN;
    total = code_off + e.len;
    if (total > WPU_GEOM_MOD_MAX || total > out_cap)
        return 0u;
    for (i = 0; i < code_off; i++)
        out[i] = 0u;
    gm_wr32(out + 0, WPU_MAGIC);
    out[4] = (uint8_t)WPU_VERSION; out[5] = 0u;
    out[6] = (uint8_t)WPU_HEADER_LEN; out[7] = 0u;
    gm_wr32(out + 8, WPU_GEOM_MODULE_ID);
    gm_wr32(out + 12, e.len);
    gm_wr32(out + 16, WPU_GEOM_MEM_CEILING);
    gm_wr32(out + 20, WPU_GEOM_STACK_CEILING);
    gm_wr32(out + 24, fuel_budget);
    gm_wr32(out + 28, caps);
    gm_wr32(out + 32, 0u);
    gm_wr32(out + 36, wpu_crc32(e.code, e.len));
    gm_wr32(out + 40, WPU_GEOM_IMPORT_COUNT);
    gm_wr32(out + 48, WPU_HOST_INPUT_LEN);
    gm_wr32(out + 52, WPU_CAP_INPUT_LEN);
    for (i = 0; i < e.len; i++)
        out[code_off + i] = e.code[i];
    return total;
}

#endif /* WPU_GEOM_MOD_H */

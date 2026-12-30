/* test-a2-A2-4149-lores-fast.c -- 65C02 guest cycle bench for the unified
 * shadow-buffered Lo-Res backend (wozcube_dlores.h, g_lores==1), A2-4149.
 *
 * Measures the exact same workload basis as A2-4132's old Lo-Res backend:
 *   begin() = clear 800-byte shadow
 *   draw_edge() = 8-bit Bresenham into the shadow (0 80STORE/SEI)
 *   hud4 = 4 direct woz_lores_hud_row() writes
 *   set_hud() = unified backend 4-line splitter
 *   end() = 20-row woz_lores_blit() to Main $0400
 * Parameters/projection match tests/guest/test-a2-A2-4132-lores-shadow.c
 * (pose 37,91,13; 40x40; aspect 1:1) for direct before/after comparison.
 *
 * Parameter block at main:0x4000 (u8 fields):
 *   +0 op: 0 no-op, 1 begin (clear 800), 2 4 direct HUD rows,
 *          3 backend set_hud(4 lines), 4 blit (20 rows), 5 cube,
 *          6 icosa, 7 torus32, 8 mesh64
 *   +1 repeats (cycle runs use 1 and 2)
 * Result block at main:0x4040:
 *   +0 op, +1 repeats, +2 modified screen-hole bytes (0..64),
 *   +3..4 16-bit page checksum (LE), +5 edges drawn in last op.
 * Halt marker: jmp $0780.
 * Compiled with sdk/maux/bin/mos-maux-clang -Oz (NOT mos-apple2-clang).
 */
#include <stdint.h>

#include "wozcube_dlores.h"
#include "wpu_geom_ref.h"

#define PARAM  ((const volatile uint8_t *)0x4000u)
#define RESULT ((volatile uint8_t *)0x4040u)
#define PAGE1  ((uint8_t *)0x0400u)
#define PAGE1V ((volatile uint8_t *)0x0400u)

#define OP_NOP    0u
#define OP_BEGIN  1u
#define OP_HUD    2u
#define OP_SETHUD 3u
#define OP_BLIT   4u
#define OP_CUBE   5u
#define OP_ICOSA  6u
#define OP_TORUS  7u
#define OP_MESH64 8u

#define TOTAL_VERTS 116u
static uint8_t px[TOTAL_VERTS];
static uint8_t py[TOTAL_VERTS];
static uint8_t pdep[TOTAL_VERTS];
static const uint8_t mesh_off[4] = { 0u, 8u, 20u, 52u };
static uint8_t outbuf[WPU_GEOM_MAX_VERTS * 4u];

static uint8_t hole_value(uint16_t off)
{
    return (uint8_t)(0xA5u ^ (uint8_t)off);
}

static void fill_holes(void)
{
    uint8_t b, j;

    for (b = 0; b < 8u; ++b) {
        for (j = 0; j < 8u; ++j) {
            uint16_t off = (uint16_t)(0x78u + (uint16_t)b * 0x80u + j);
            PAGE1V[off] = hole_value(off);
        }
    }
}

static uint8_t count_bad_holes(void)
{
    uint8_t bad = 0, b, j;

    for (b = 0; b < 8u; ++b) {
        for (j = 0; j < 8u; ++j) {
            uint16_t off = (uint16_t)(0x78u + (uint16_t)b * 0x80u + j);
            if (PAGE1V[off] != hole_value(off))
                ++bad;
        }
    }
    return bad;
}

static void init_endpoints(void)
{
    uint8_t m, v;

    for (m = 0; m < 4u; ++m) {
        const wpu_geom_mesh_t *mesh = &wpu_geom_meshes[m];
        (void)wpu_geom_ref_project(mesh->v, mesh->nv, 37u, 91u, 13u,
                                   40, 40, 1, 1, outbuf);
        for (v = 0; v < mesh->nv; ++v) {
            uint8_t off = (uint8_t)(mesh_off[m] + v);
            px[off] = outbuf[(uint16_t)v * 4u];
            py[off] = outbuf[(uint16_t)v * 4u + 1u];
            pdep[off] = outbuf[(uint16_t)v * 4u + 2u];
        }
    }
}

static uint8_t draw_mesh_shadow(uint8_t m)
{
    const wpu_geom_mesh_t *mesh = &wpu_geom_meshes[m];
    uint8_t e, n = mesh->ne;
    uint8_t off = mesh_off[m];

    for (e = 0; e < n; ++e) {
        uint8_t a = mesh->e[e][0];
        uint8_t b = mesh->e[e][1];
        wozcube_color_draw_edge((int16_t)px[(uint8_t)(off + a)],
                                (int16_t)py[(uint8_t)(off + a)],
                                (int16_t)px[(uint8_t)(off + b)],
                                (int16_t)py[(uint8_t)(off + b)],
                                pdep[(uint8_t)(off + a)]);
    }
    return n;
}

static void draw_hud_rows(void)
{
    woz_lores_hud_row(PAGE1, 0, "WOZCUBE LORES SHADOW");
    woz_lores_hud_row(PAGE1, 1, "FPS:60.0 SPEEDUP:1.00x F:1");
    woz_lores_hud_row(PAGE1, 2, "WPU:OK IN:12 OUT:32");
    woz_lores_hud_row(PAGE1, 3, "8-BIT BRESENHAM + BLIT");
}

static void draw_set_hud4(void)
{
    wozcube_color_set_hud(
        "WOZCUBE LORES SHADOW\n"
        "FPS:60.0 SPEEDUP:1.00x F:1\n"
        "WPU:OK IN:12 OUT:32\n"
        "8-BIT BRESENHAM + BLIT");
}

static uint16_t page_sum(void)
{
    uint16_t s = 0;
    uint16_t i;

    for (i = 0; i < 1024u; ++i)
        s = (uint16_t)(s + PAGE1V[i]);
    return s;
}

int main(void)
{
    uint8_t op = PARAM[0];
    uint8_t reps = PARAM[1];
    uint8_t r, edges = 0;
    uint16_t sum;
    woz_lores_saved_t st;

    /* Derive the mode from the volatile PARAM block so LLVM-MOS cannot
     * constant-fold wozcube_color_is_dbl() and dead-code-eliminate the
     * runtime g_lores == 2 checks that shipped wozcube.bin executes. */
    g_lores = (PARAM[0] == 255u) ? 2 : 1;
    init_endpoints();
    fill_holes();
    woz_lores_enter(&st);

    for (r = 0; r < reps; ++r) {
        switch (op) {
        case OP_BEGIN:
            wozcube_color_begin();
            break;
        case OP_HUD:
            draw_hud_rows();
            break;
        case OP_SETHUD:
            draw_set_hud4();
            break;
        case OP_BLIT:
            (void)wozcube_color_end();
            break;
        case OP_CUBE:
            edges = draw_mesh_shadow(0u);
            break;
        case OP_ICOSA:
            edges = draw_mesh_shadow(1u);
            break;
        case OP_TORUS:
            edges = draw_mesh_shadow(2u);
            break;
        case OP_MESH64:
            edges = draw_mesh_shadow(3u);
            break;
        default:
            break;
        }
    }

    woz_lores_leave(&st);

    sum = page_sum();
    RESULT[0] = op;
    RESULT[1] = reps;
    RESULT[2] = count_bad_holes();
    RESULT[3] = (uint8_t)(sum & 0xFFu);
    RESULT[4] = (uint8_t)(sum >> 8);
    RESULT[5] = edges;
    __asm__ volatile("jmp $0780");
    return 0;
}

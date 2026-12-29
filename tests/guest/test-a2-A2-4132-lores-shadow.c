/* test-a2-A2-4132-lores-shadow.c -- 65C02 guest verification and cycle
 * bench for the shadow-buffered 8-bit Bresenham Lo-Res backend (A2-4132,
 * gh#93 Lane B).
 *
 * Measures the new backend path in wozcube_lores.h directly on a2emu65:
 *   begin() = memset(shadow, 0, 800)
 *   draw_edge() = 8-bit Bresenham into the shadow (0 80STORE/SEI)
 *   set_hud() = 4 x 40-byte HUD rows via woz_lores_hud_row()
 *   end() = 20-row woz_lores_blit() to Main $0400 (20 80STORE brackets)
 * All endpoint projections match tests/guest/test-a2-A2-4117-woz-lores.c
 * (pose 37,91,13; 40x40; aspect 1:1) so cycles compare directly against
 * the f06f8776 raster numbers.
 *
 * Parameter block at main:0x4000 (u8 fields):
 *   +0 op: 0 no-op, 1 begin (memset 800), 2 4 direct HUD rows,
 *          3 blit (20 rows), 4 cube, 5 icosa, 6 torus32, 7 mesh64,
 *          8 backend set_hud(4 lines)
 *   +1 repeats (cycle runs use 1 and 2)
 * Result block at main:0x4040:
 *   +0 op, +1 repeats, +2 modified screen-hole bytes (0..64),
 *   +3..4 16-bit page checksum (LE), +5 edges drawn in last op.
 * Halt marker: jmp $0780 (same convention as A2-4098/A2-4117).
 * Compiled with sdk/maux/bin/mos-maux-clang -Oz (NOT mos-apple2-clang).
 */
#include <stdint.h>

#include "wozcube_lores.h"
#include "wpu_geom_ref.h"

#define PARAM  ((const volatile uint8_t *)0x4000u)
#define RESULT ((volatile uint8_t *)0x4040u)
#define PAGE1  ((uint8_t *)0x0400u)
#define PAGE1V ((volatile uint8_t *)0x0400u)

#define OP_NOP    0u
#define OP_BEGIN  1u
#define OP_HUD    2u
#define OP_BLIT   3u
#define OP_CUBE   4u
#define OP_ICOSA  5u
#define OP_TORUS  6u
#define OP_MESH64 7u
#define OP_SETHUD 8u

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
        wozcube_lores_draw_edge((int16_t)px[(uint8_t)(off + a)],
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
    wozcube_lores_set_hud(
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

    init_endpoints();
    fill_holes();
    woz_lores_enter(&st);

    for (r = 0; r < reps; ++r) {
        switch (op) {
        case OP_BEGIN:
            wozcube_lores_begin();
            break;
        case OP_HUD:
            draw_hud_rows();
            break;
        case OP_BLIT:
            (void)wozcube_lores_end();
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
        case OP_SETHUD:
            draw_set_hud4();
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

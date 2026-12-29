/* test-a2-A2-4142-dlores.c -- 65C02 guest verification and cycle bench for
 * the 16-color Mixed-Mode Double Lo-Res backend (A2-4142, gh#93).
 *
 * Executes in RamWorks bank 3 (aux3:$0800, $C073=3, ALTZP=1, RAMRD=RAMWRT=1)
 * just like a Wozix user process, so every Aux display write exercises the
 * shipped Bank-0 Main-page-1 copy path (never 80STORE+TXTPAGE2).
 *
 * Workload ops at aux3:0x4000 (u8 +0 op, +1 repeats):
 *   0 NOP, 1 begin (clear 1600-B shadow), 2 set_hud (4x80-col HUD),
 *   3 end (Aux0+Main blit), 4 cube, 5 icosa, 6 torus32, 7 mesh64,
 *   8 BANKS (real shipped blit + HUD; physical Main+Aux0/hole proof).
 *
 * The Python driver preloads both physical pages with sentinel rows/holes,
 * enters aux3 via a Main page-1 trampoline, loads BANK_ID ($FF2E)=3, and
 * dumps physical main:$0400, aux0:$0400 plus both shadows.
 *
 * Result block aux3:0x4040: +0 op, +1 repeats, +2 bad holes (0),
 * +3..4 reserved (0), +5 edges drawn.  BANKS copies the final Aux shadow
 * to aux3:0x5000 (800 B) and Main shadow to aux3:0x5400 (800 B).
 * Halt: jmp $0780.  Compile with sdk/maux/bin/mos-maux-clang -Oz.
 */
#include <stdint.h>
#include "wozcube_dlores.h"
#include "wpu_geom_ref.h"

#define PARAM  ((const volatile uint8_t *)0x4000u)
#define RESULT ((volatile uint8_t *)0x4040u)
#define DUMP_AUX ((uint8_t *)0x5000u)
#define DUMP_MAIN ((uint8_t *)0x5400u)

#define OP_NOP    0u
#define OP_BEGIN  1u
#define OP_HUD    2u
#define OP_BLIT   3u
#define OP_CUBE   4u
#define OP_ICOSA  5u
#define OP_TORUS  6u
#define OP_MESH64 7u
#define OP_BANKS  8u
#define TOTAL_VERTS 116u
static uint8_t px[TOTAL_VERTS];
static uint8_t py[TOTAL_VERTS];
static uint8_t pdep[TOTAL_VERTS];
static const uint8_t mesh_off[4] = { 0u, 8u, 20u, 52u };
static uint8_t outbuf[WPU_GEOM_MAX_VERTS * 4u];

static void init_endpoints(void)
{
    uint8_t m, v;

    for (m = 0; m < 4u; ++m) {
        const wpu_geom_mesh_t *mesh = &wpu_geom_meshes[m];
        (void)wpu_geom_ref_project(mesh->v, mesh->nv, 37u, 91u, 13u,
                                   80, 40, 1, 1, outbuf);
        for (v = 0; v < mesh->nv; ++v) {
            uint8_t off = (uint8_t)(mesh_off[m] + v);
            px[off] = outbuf[(uint16_t)v * 4u];
            py[off] = outbuf[(uint16_t)v * 4u + 1u];
            pdep[off] = outbuf[(uint16_t)v * 4u + 2u];
        }
    }
}

static uint8_t draw_mesh(uint8_t m)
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

static void draw_set_hud4(void)
{
    wozcube_color_set_hud(
        "WOZCUBE DLORES SHADOW\n"
        "FPS:60.0 SPEEDUP:1.00x F:1\n"
        "WPU:OK IN:12 OUT:32\n"
        "80x40 AUX+MAIN 16-COLOR");
}

static void dump_shadows(void)
{
    uint16_t i;
    for (i = 0; i < 800u; ++i) {
        DUMP_AUX[i] = woz_dlores_aux[i];
        DUMP_MAIN[i] = woz_dlores_main[i];
    }
}

int main(void)
{
    uint8_t op = PARAM[0];
    uint8_t reps = PARAM[1];
    uint8_t r, edges = 0;
    woz_dlores_saved_t st;

    g_lores = (PARAM[0] == 255u) ? 1 : 2;
    init_endpoints();
    woz_dlores_enter(&st);

    for (r = 0; r < reps; ++r) {
        switch (op) {
        case OP_BEGIN:
            wozcube_color_begin();
            break;
        case OP_HUD:
            draw_set_hud4();
            break;
        case OP_BLIT:
            (void)wozcube_color_end();
            break;
        case OP_CUBE:
            edges = draw_mesh(0u);
            break;
        case OP_ICOSA:
            edges = draw_mesh(1u);
            break;
        case OP_TORUS:
            edges = draw_mesh(2u);
            break;
        case OP_MESH64:
            edges = draw_mesh(3u);
            break;
        case OP_BANKS:
            wozcube_color_begin();
            edges = draw_mesh(0u);
            (void)wozcube_color_end(); /* shipped Aux0+Main blit, rows 0..19 */
            draw_set_hud4();           /* shipped HUD interleave, rows 20..23 */
            dump_shadows();
            break;
        default:
            break;
        }
    }

    woz_dlores_leave(&st);

    RESULT[0] = op;
    RESULT[1] = reps;
    RESULT[2] = 0u;
    RESULT[3] = 0u;
    RESULT[4] = 0u;
    RESULT[5] = edges;
    __asm__ volatile("jmp $0780");
    return 0;
}

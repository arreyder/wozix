/* test-a2-A2-4117-woz-lores.c -- 65C02 guest verification and cycle bench
 * for woz_lores.h in a2emu65 (A2-4117, gh#93 Lane B).
 *
 * Parameter block at main:0x4000 (u8 fields):
 *   +0 op: 0 no-op, 1 clear, 2 4-line HUD, 3 cube (12e), 4 icosa (30e),
 *          5 torus32 (64e), 6 mesh64 (128e), 7 full verify sequence
 *   +1 repeats (cycle runs use 1 and 2; full uses 1)
 * Result block at main:0x4040:
 *   +0 op, +1 repeats, +2 modified screen-hole bytes (0..64),
 *   +3..4 16-bit page checksum (LE), +5 edges drawn in last op.
 * Halt marker: jmp $0780 (same convention as A2-4098 bench_geom_65c02.c).
 * Compiled with sdk/maux/bin/mos-maux-clang -Oz (NOT mos-apple2-clang).
 */
#include <stdint.h>

#include "woz_lores.h"
#include "wpu_geom_ref.h"

#define PARAM  ((const volatile uint8_t *)0x4000u)
#define RESULT ((volatile uint8_t *)0x4040u)
#define PAGE1  ((uint8_t *)0x0400u)
#define PAGE1V ((volatile uint8_t *)0x0400u)

#define OP_NOP    0u
#define OP_CLEAR  1u
#define OP_HUD    2u
#define OP_CUBE   3u
#define OP_ICOSA  4u
#define OP_TORUS  5u
#define OP_MESH64 6u
#define OP_FULL   7u

#define TOTAL_VERTS 116u /* 8 + 12 + 32 + 64 */
#define TOTAL_EDGES 234u /* 12 + 30 + 64 + 128 */

static uint8_t px[TOTAL_VERTS];
static uint8_t py[TOTAL_VERTS];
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
            px[(uint8_t)(mesh_off[m] + v)] =
                (uint8_t)(outbuf[(uint16_t)v * 4u] |
                          ((outbuf[(uint16_t)v * 4u + 3u] & 3u) << 8));
            py[(uint8_t)(mesh_off[m] + v)] =
                outbuf[(uint16_t)v * 4u + 1u];
        }
    }
}

static uint8_t draw_mesh(uint8_t m, uint8_t seed)
{
    const wpu_geom_mesh_t *mesh = &wpu_geom_meshes[m];
    uint8_t e, n = mesh->ne;
    uint8_t off = mesh_off[m];

    for (e = 0; e < n; ++e) {
        uint8_t a = mesh->e[e][0];
        uint8_t b = mesh->e[e][1];
        uint8_t color = (uint8_t)((e + seed) & 0x0Fu);
        woz_lores_line(PAGE1, px[(uint8_t)(off + a)], py[(uint8_t)(off + a)],
                       px[(uint8_t)(off + b)], py[(uint8_t)(off + b)], color);
    }
    return n;
}

static void draw_hud(void)
{
    static const char h0[] = "WOZGL LORES 40x40";
    static const char h1[] = "A2-4117 MIXED PAGE1";
    static const char h2[] = "EDGES 12/30/64/128";
    static const char h3[] = "0 KERNEL BYTES";

    woz_lores_hud_row(PAGE1, 0, h0);
    woz_lores_hud_row(PAGE1, 1, h1);
    woz_lores_hud_row(PAGE1, 2, h2);
    woz_lores_hud_row(PAGE1, 3, h3);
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
        case OP_CLEAR:
            woz_lores_clear(PAGE1, (uint8_t)(r + 1u));
            break;
        case OP_HUD:
            draw_hud();
            break;
        case OP_CUBE:
            edges = draw_mesh(0u, (uint8_t)(r + 1u));
            break;
        case OP_ICOSA:
            edges = draw_mesh(1u, (uint8_t)(r + 1u));
            break;
        case OP_TORUS:
            edges = draw_mesh(2u, (uint8_t)(r + 1u));
            break;
        case OP_MESH64:
            edges = draw_mesh(3u, (uint8_t)(r + 1u));
            break;
        case OP_FULL:
            woz_lores_clear(PAGE1, 1u);
            edges = draw_mesh(0u, 1u);
            draw_hud();
            woz_lores_clear(PAGE1, 2u);
            edges = (uint8_t)(edges + draw_mesh(1u, 2u));
            draw_hud();
            woz_lores_clear(PAGE1, 3u);
            edges = (uint8_t)(edges + draw_mesh(2u, 3u));
            draw_hud();
            woz_lores_clear(PAGE1, 4u);
            edges = (uint8_t)(edges + draw_mesh(3u, 4u));
            draw_hud();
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

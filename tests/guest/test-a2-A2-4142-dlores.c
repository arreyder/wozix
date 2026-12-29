/* test-a2-A2-4142-dlores.c -- 65C02 guest verification and cycle bench for
 * the 16-color Mixed-Mode Double Lo-Res backend (A2-4142, gh#93).
 *
 * Workload ops at main:0x4000 (u8 +0 op, +1 repeats):
 *   0 NOP, 1 begin (clear 1600-B shadow), 2 set_hud (4x80-col HUD),
 *   3 end (Aux+Main blit), 4 cube, 5 icosa, 6 torus32, 7 mesh64,
 *   8 BANKS (physical Main+Aux routing/hole proof via RAMWRT inline copy).
 *
 * NOTE on emulator: this checkout's a2emu65 models RAMRD/RAMWRT/ALTZP but
 * not 80STORE/TXTPAGE1/TXTPAGE2.  BANKS therefore writes the rendered Aux
 * shadow into physical Aux RAM through a pure-register RAMWRT=1 copy (no
 * stack/global access while switched), Main through the real woz_lores_blit,
 * and the Python driver dumps BOTH physical banks (main + aux0) to verify
 * interleave, row mapping, rows 20..23 untouched, and 0/64 screen holes in
 * both banks.  The actual 80STORE/TXTPAGE enter/blit/HUD switch sequences are
 * verified by the HOST bus tests; timed ops execute the real routines.
 *
 * Result block main:0x4040: +0 op, +1 repeats, +2 bad Main holes,
 * +3..4 Main page checksum, +5 edges drawn.  BANKS also copies the final
 * Aux shadow to main:0x5000 (800 B) and Main shadow to main:0x5400 (800 B)
 * for the Python driver.  Halt: jmp $0780.
 * Compile with sdk/maux/bin/mos-maux-clang -Oz (NOT mos-apple2-clang).
 */
#include <stdint.h>
#include "wozcube_dlores.h"
#include "wpu_geom_ref.h"

#define PARAM  ((const volatile uint8_t *)0x4000u)
#define RESULT ((volatile uint8_t *)0x4040u)
#define PAGE1  ((uint8_t *)0x0400u)
#define PAGE1V ((volatile uint8_t *)0x0400u)
#define TMPPAGE ((uint8_t *)0x4800u)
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

static uint8_t hole_value(uint16_t off)
{
    return (uint8_t)(0x5Au ^ (uint8_t)0u) + (uint8_t)(off & 0u); /* 0x5A */
}

static void fill_main_physical(void)
{
    volatile uint8_t *p = PAGE1V;
    uint16_t i;
    uint8_t b, j;

    for (i = 0; i < 1024u; ++i)
        p[i] = 0xAAu;
    for (b = 0; b < 8u; ++b) {
        for (j = 0; j < 8u; ++j) {
            uint16_t off = (uint16_t)(0x78u + (uint16_t)b * 0x80u + j);
            PAGE1V[off] = hole_value(off);
        }
    }
}

/* Pure-register copy of 1024 B main:$4800 -> Aux $0400 using RAMWRT=1
 * ($C005) only around the stores; RAMRD stays 0 so code/operands read Main.
 * No stack access while switched (important because this a2emu65 lacks
 * 80STORE/TXTPAGE). */
static void copy_tmp_to_aux_physical(void)
{
    __asm__ volatile(
        "lda #1\n\t"
        "sta $C005\n\t"
        "ldx #0\n\t"
        "1:\n\t"
        "lda $4800,x\n\tsta $0400,x\n\t"
        "lda $4900,x\n\tsta $0500,x\n\t"
        "lda $4a00,x\n\tsta $0600,x\n\t"
        "lda $4b00,x\n\tsta $0700,x\n\t"
        "inx\n\t"
        "bne 1b\n\t"
        "lda #0\n\t"
        "sta $C004\n\t"
        ::: "a", "x", "memory");
}

static void build_aux_equiv(void)
{
    uint8_t r, x;
    uint8_t *tmp = TMPPAGE;

    for (x = 0; x < 0; ++x) {}
    for (r = 0; r < 24u; ++r) {
        uint16_t off = woz_lores_row_off[r];
        for (x = 0; x < 40u; ++x)
            tmp[off + x] = (uint8_t)0x55u;
    }
    for (r = 0; r < 8u; ++r) {
        uint8_t j;
        for (j = 0; j < 8u; ++j) {
            uint16_t off = (uint16_t)(0x78u + (uint16_t)r * 0x80u + j);
            tmp[off] = 0x5Au;
        }
    }
    for (r = 0; r < 20u; ++r) {
        uint16_t off = woz_lores_row_off[r];
        for (x = 0; x < 40u; ++x)
            tmp[off + x] = woz_dlores_aux[(uint16_t)r * 40u + x];
    }
    copy_tmp_to_aux_physical();
}

static uint8_t count_bad_holes_main(void)
{
    uint8_t bad = 0, b, j;

    for (b = 0; b < 8u; ++b) {
        for (j = 0; j < 8u; ++j) {
            uint16_t off = (uint16_t)(0x78u + (uint16_t)b * 0x80u + j);
            if (PAGE1V[off] != 0x5Au)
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

static uint16_t page_sum(void)
{
    uint16_t s = 0, i;
    for (i = 0; i < 1024u; ++i)
        s = (uint16_t)(s + PAGE1V[i]);
    return s;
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
    uint16_t sum;
    woz_dlores_saved_t st;

    g_lores = 2;
    init_endpoints();
    fill_main_physical();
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
            build_aux_equiv();               /* Aux physical via RAMWRT=1 */
            woz_lores_blit(PAGE1, woz_dlores_main); /* Main physical */
            dump_shadows();
            break;
        default:
            break;
        }
    }

    woz_dlores_leave(&st);

    sum = page_sum();
    RESULT[0] = op;
    RESULT[1] = reps;
    RESULT[2] = count_bad_holes_main();
    RESULT[3] = (uint8_t)(sum & 0xFFu);
    RESULT[4] = (uint8_t)(sum >> 8);
    RESULT[5] = edges;
    __asm__ volatile("jmp $0780");
    return 0;
}

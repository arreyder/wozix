/* raster_ref.c -- A2-4116 (gh#69) independent C reference for the
 * a2fpga_raster.v Slice-1 wireframe rasterizer.
 *
 *   raster_ref gen PROG.hex REF.txt   write the testbench command program
 *                                     and the reference front-buffer dumps
 *   raster_ref cmp REF.txt RTL.txt OUTPREFIX
 *                                     compare EVERY pixel of every dumped
 *                                     frame, write OUTPREFIX<N>.ppm, print
 *                                     lit-pixel counts; exit 1 on mismatch
 *
 * Frames: (0) canonical wozcube cube pose projected to 128x120 with
 * apps/maux/wozcube_geom.h, (1) multi-octant / H / V / single-pixel /
 * erase / rejected-out-of-bounds stress, (2) mesh64 (64v/128e) projected
 * with firmware/wpu-runtime wpu_geom_ref.h.  The reference keeps its own
 * framebuffer model (two 128x120 1-bit buffers, back-buffer drawing,
 * swap) and an all-octant integer Bresenham written from the textbook
 * definition, independent of the RTL source.
 *
 * Program format (one op per line, 6 hex bytes "op a b c d e"):
 *   01 CLEAR   02 LINE x0 y0 x1 y1 color   03 SWAP (wait vblank edge)
 *   04 DUMP front buffer through the scanout port
 *   05 MARK_BEGIN id   06 MARK_END id      07 EXPECT_ERR   00 END
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../apps/maux/wozcube_geom.h"
#include "../../wpu-runtime/include/wpu_geom_ref.h"

#define W 128
#define H 120

static uint8_t fb[2][H][W];
static int front;
static FILE *prog, *ref;

static void op(int o, int a, int b, int c, int d, int e)
{
    fprintf(prog, "%02x%02x%02x%02x%02x%02x\n", o, a, b, c, d, e);
}

/* Textbook all-octant integer Bresenham. Returns 0 if rejected. */
static int line(int x0, int y0, int x1, int y1, int color)
{
    int dx, dy, sx, sy, err;
    if (x0 < 0 || x0 >= W || x1 < 0 || x1 >= W || y0 < 0 || y0 >= H ||
        y1 < 0 || y1 >= H)
        return 0;
    dx = abs(x1 - x0); dy = -abs(y1 - y0);
    sx = x0 < x1 ? 1 : -1; sy = y0 < y1 ? 1 : -1;
    err = dx + dy;
    for (;;) {
        fb[!front][y0][x0] = (uint8_t)(color & 1);
        if (x0 == x1 && y0 == y1) break;
        {
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
    }
    return 1;
}
static void do_line(int x0, int y0, int x1, int y1, int c)
{
    op(2, x0, y0, x1, y1, c);
    if (!line(x0, y0, x1, y1, c)) op(7, 0, 0, 0, 0, 0);
}
static void do_clear(void) { op(1, 0, 0, 0, 0, 0); memset(fb[!front], 0, sizeof fb[0]); }
static void do_swap(void) { op(3, 0, 0, 0, 0, 0); front = !front; }
static void do_dump(void)
{
    int y, x;
    op(4, 0, 0, 0, 0, 0);
    for (y = 0; y < H; y++) {
        for (x = 0; x < W; x++) fputc('0' + fb[front][y][x], ref);
        fputc('\n', ref);
    }
}

static int gen(const char *pp, const char *rp)
{
    woz_state_t st;
    woz_pt_t pt[8];
    uint8_t out[256];
    int i, k;
    prog = fopen(pp, "w"); ref = fopen(rp, "w");
    if (!prog || !ref) return 2;

    /* Frame 0: canonical cube pose (woz_init + 10 woz_advance steps). */
    woz_init(&st);
    for (i = 0; i < 10; i++) woz_advance(&st);
    woz_project(&st, W, H, 1, 1, pt);
    op(5, 0, 0, 0, 0, 0); do_clear(); op(6, 0, 0, 0, 0, 0);       /* clear_cycles */
    op(5, 1, 0, 0, 0, 0);
    for (i = 0; i < 12; i++)
        do_line(pt[woz_edges[i][0]].x, pt[woz_edges[i][0]].y,
                pt[woz_edges[i][1]].x, pt[woz_edges[i][1]].y, 1);
    op(6, 1, 0, 0, 0, 0);                                           /* cube_12_edges */
    do_swap(); do_dump();

    /* Frame 1: stress -- 8 octants from the centre, H/V/single pixel,
     * corners, erase, and rejected out-of-bounds lines. */
    do_clear();
    {
        static const int pts[][2] = {{120, 70}, {74, 110}, {54, 110}, {8, 70},
                                     {8, 50}, {54, 5}, {74, 5}, {120, 50}};
        for (i = 0; i < 8; i++) do_line(64, 60, pts[i][0], pts[i][1], 1);
        for (i = 0; i < 8; i++) do_line(pts[i][0], pts[i][1], 64, 60, 1); /* reversed */
    }
    do_line(0, 0, 127, 0, 1);        /* horizontal, full width */
    do_line(127, 119, 0, 119, 1);    /* horizontal reversed, last row */
    do_line(0, 0, 0, 119, 1);        /* vertical */
    do_line(127, 119, 127, 0, 1);    /* vertical reversed */
    do_line(5, 7, 5, 7, 1);          /* single pixel */
    do_line(0, 119, 127, 0, 1);      /* full diagonal */
    do_line(10, 60, 118, 60, 0);     /* erase across the star */
    do_line(3, 120, 40, 40, 1);      /* rejected: y0 = 120 */
    do_line(3, 40, 40, 127, 1);      /* rejected: y1 = 127 */
    do_line(128, 40, 40, 40, 1);     /* rejected: x0 = 128 (bit 7, no alias) */
    do_line(40, 40, 200, 40, 1);     /* rejected: x1 = 200 (bit 7, no alias) */
    do_line(40, 128, 40, 40, 1);     /* rejected: y0 = 128 (bit 7, no alias) */
    do_line(40, 40, 40, 246, 1);     /* rejected: y1 = 246 (-10, no alias) */
    do_swap(); do_dump();

    /* Frame 2: mesh64 (64 v / 128 e) at 128x120, ax=40 ay=90 az=25. */
    wpu_geom_ref_project(wpu_geom_meshes[3].v, 64, 40, 90, 25, W, H, 1, 1, out);
    do_clear();
    op(5, 2, 0, 0, 0, 0);
    for (k = 0; k < 128; k++) {
        const uint8_t *a = out + 4 * wpu_geom_meshes[3].e[k][0];
        const uint8_t *b = out + 4 * wpu_geom_meshes[3].e[k][1];
        do_line(a[0], a[1], b[0], b[1], 1);
    }
    op(6, 2, 0, 0, 0, 0);                                           /* mesh64_128_edges */
    do_swap(); do_dump();
    op(0, 0, 0, 0, 0, 0);
    fclose(prog); fclose(ref);
    return 0;
}

static int cmp(const char *rp, const char *tp, const char *pre)
{
    FILE *a = fopen(rp, "r"), *b = fopen(tp, "r");
    char la[256], lb[256];
    int frame = 0, row = 0, bad = 0, lit = 0;
    FILE *ppm = NULL;
    char name[512];
    if (!a || !b) { fprintf(stderr, "raster_ref: cannot open dumps\n"); return 2; }
    for (;;) {
        char *ra = fgets(la, sizeof la, a), *rb = fgets(lb, sizeof lb, b);
        int x;
        if (!ra && !rb) break;
        if (!ra || !rb) { fprintf(stderr, "raster_ref: dump length mismatch at frame %d row %d\n", frame, row); return 1; }
        if (row == 0) {
            snprintf(name, sizeof name, "%s%d.ppm", pre, frame);
            ppm = fopen(name, "w");
            if (!ppm) return 2;
            fprintf(ppm, "P3\n%d %d\n1\n", W, H);
            lit = 0;
        }
        for (x = 0; x < W; x++) {
            int pa = la[x] - '0', pb = lb[x] - '0';
            if ((pa != 0 && pa != 1) || pa != pb) {
                if (bad < 10)
                    fprintf(stderr, "MISMATCH frame %d x=%d y=%d ref=%c rtl=%c\n", frame, x, row, la[x], lb[x]);
                bad++;
            }
            lit += pb == 1;
            fprintf(ppm, pb == 1 ? "0 1 0 " : "0 0 0 ");
        }
        fputc('\n', ppm);
        if (++row == H) {
            fclose(ppm);
            printf("frame %d: %d x %d pixels compared, lit=%d, ppm=%s\n", frame, W, H, lit, name);
            row = 0;
            frame++;
        }
    }
    printf("raster_ref: frames=%d pixels=%d mismatches=%d\n", frame, frame * W * H, bad);
    return bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "gen")) return gen(argv[2], argv[3]);
    if (argc == 5 && !strcmp(argv[1], "cmp")) return cmp(argv[2], argv[3], argv[4]);
    fprintf(stderr, "usage: raster_ref gen PROG REF | cmp REF RTL OUTPREFIX\n");
    return 2;
}

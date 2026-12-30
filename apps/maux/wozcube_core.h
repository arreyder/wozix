/* wozcube_core.h -- legacy 80x24 render + argv parsing (A2-4083, split
 * A2-4088). Geometry/projection now live in wozcube_geom.h; the ASCII
 * renderer backend lives in wozcube_ascii.h. This header keeps the
 * original 80x24 frame render (byte-identical frames to A2-4083) and
 * the guest argv parser. */
#ifndef MAUX_WOZCUBE_CORE_H
#define MAUX_WOZCUBE_CORE_H
#include <stdint.h>
#include <string.h>
#include "wozcube_geom.h"

#define WOZ_COLS 80
#define WOZ_ROWS 24
#define WOZ_HALF 40

/* Legacy 80x24 projector (pre-A2-4088): byte-identical to the original
 * woz_project(x,y,z) so woz_render frames do not change. New code
 * should use geom woz_project(state, vp_w, vp_h, aspect_x, aspect_y). */
static void woz_project80(int16_t x, int16_t y, int16_t z, int *sx, int *sy)
{
    int depth = 180 + z;
    int px, py;
    if (depth < 40) depth = 40;
    px = 40 + (x * 72) / depth;
    py = 11 + (y * 36) / depth;
    if (px < 0) px = 0;
    if (px > 79) px = 79;
    if (py < 0) py = 0;
    if (py > 22) py = 22;
    *sx = (int)px; *sy = (int)py;
}
static void woz_line(char frame[][WOZ_COLS + 1], int x0, int y0, int x1, int y1, char ch)
{
    int dx = x1 >= x0 ? x1 - x0 : x0 - x1;
    int dy = y1 >= y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx - dy, x = x0, y = y0;
    for (;;) {
        if (x >= 0 && x < WOZ_COLS && y >= 0 && y < 23) frame[y][x] = ch;
        if (x == x1 && y == y1) break;
        { int e2 = 2 * err;
          if (e2 > -dy) { err -= dy; x += sx; }
          if (e2 < dx) { err += dx; y += sy; } }
    }
}
/* Render into frame[24][81]: rows 0..22 cube, row 23 HUD. */
static WOZ_UNUSED void woz_render(const woz_state_t *s, char frame[][WOZ_COLS + 1],
                       unsigned fps_x10)
{

    int16_t rx[8], ry[8], rz[8];
    int px[8], py[8];
    int r, c, i, e;
    for (r = 0; r < WOZ_ROWS; r++) {
        for (c = 0; c < WOZ_COLS; c++) frame[r][c] = ' ';
        frame[r][WOZ_COLS] = '\0';
    }
    for (i = 0; i < 8; i++) {
        woz_rotate(s, woz_vert[i][0], woz_vert[i][1], woz_vert[i][2], &rx[i], &ry[i], &rz[i]);
        woz_project80(rx[i], ry[i], rz[i], &px[i], &py[i]);
    }
    for (e = 0; e < 12; e++) {
        int a = woz_edges[e][0], b = woz_edges[e][1];
        int zavg = (rz[a] + rz[b]) / 2;
        char ch = zavg > 15 ? '#' : (zavg < -15 ? '.' : '*');
        woz_line(frame, px[a], py[a], px[b], py[b], ch);
    }
    for (i = 0; i < 8; i++) frame[py[i]][px[i]] = '@';
    /* HUD row 23, manual digits (no printf in core). */
    {
        char *p = frame[23];
        const char *pre = "WOZCUBE frame=";
        uint32_t f = s->frame, v;
        char tmp[12]; int n = 0, k;
        while (*pre) *p++ = *pre++;
        v = f; if (!v) tmp[n++] = '0';
        while (v) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
        for (k = n - 1; k >= 0; k--) *p++ = tmp[k];
        pre = " fps=";
        while (*pre) *p++ = *pre++;
        v = fps_x10 / 10u; n = 0;
        if (!v) tmp[n++] = '0';
        while (v) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
        for (k = n - 1; k >= 0; k--) *p++ = tmp[k];
        *p++ = '.'; *p++ = (char)('0' + (fps_x10 % 10u));
        pre = s->axes ? "  [space]pause [+/-]speed [a]axes [q]quit"
                      : "  XY    [space]pause [+/-]speed [a]axes [q]quit";
        while (*pre && p < frame[23] + WOZ_COLS) *p++ = *pre++;
        *p = '\0';
    }
}
/* Guest argv may be high-bit staged ($80 set, cmdsim/kernel convention);
 * compare with bit7 masked so host and guest agree. */
static int woz_streq(const char *a, const char *b)
{
    while (*b) {
        if (((unsigned char)*a & 0x7Fu) != (unsigned char)*b) return 0;
        a++; b++;
    }
    return (*a & 0x7F) == 0;
}
/* Parse --frames N / --ascii / --backend NAME. Returns 0 ok, 1 help, 2 bad.
 * *backend (if non-NULL) receives the --backend value or NULL if absent;
 * --ascii sets it to "ascii" only when no --backend was given, so an
 * explicit unknown --backend is never masked by a trailing --ascii.
 * Backend-name validation (unknown ->
 * supported list + exit 2) is the caller's job: see wozcube.c. */
static int woz_parse(int argc, char **argv, uint32_t *frames,
                     int *has_frames, int *ascii, const char **backend)
{
    int i;
    *frames = 0; *has_frames = 0; *ascii = 0;
    if (backend) *backend = NULL;
    for (i = 1; i < argc; i++) {
        if (woz_streq(argv[i], "-h") || woz_streq(argv[i], "--help"))
            return 1;
        if (woz_streq(argv[i], "--ascii")) { *ascii = 1; if (backend && !*backend) *backend = "ascii"; continue; }
        if (woz_streq(argv[i], "--backend")) {
            if (i + 1 >= argc) return 2;
            if (backend) *backend = argv[++i];
            else i++;
            continue;
        }
        if (woz_streq(argv[i], "--frames")) {
            const char *a; uint32_t v = 0;
            if (i + 1 >= argc) return 2;
            a = argv[++i];
            if (!((*a & 0x7F))) return 2;
            while ((*a & 0x7F)) {
                char d = (char)(*a & 0x7F);
                if (d < '0' || d > '9') return 2;
                v = v * 10u + (uint32_t)(d - '0');
                if (v > 100000u) return 2;
                a++;
            }
            *frames = v; *has_frames = 1; continue;
        }
        return 2;
    }
    return 0;
}
#endif

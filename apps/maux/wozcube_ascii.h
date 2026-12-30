/* wozcube_ascii.h -- backend #1: 80x24 remote-compatible ASCII (A2-4088).
 * Implements woz_backend_t over an in-memory 24x81 cell buffer; the
 * guest program emits it either as plain rows (--ascii) or as diff
 * ANSI (default). Owns no I/O itself. */
#ifndef MAUX_WOZCUBE_ASCII_H
#define MAUX_WOZCUBE_ASCII_H
#include "wozcube_geom.h"

#define WOZ_ASCII_COLS 80
#define WOZ_ASCII_ROWS 24
#define WOZ_ASCII_LORES_FB_BYTES 800

/* Backend #1 (ASCII cell buffer, 1944 B), backend #2 (Lo-Res shadow
 * framebuffer, 20x40 = 800 B), and backend #3 (Double Lo-Res shadow,
 * Aux[800] + Main[800] = 1,600 B) are mutually exclusive display
 * backends.  Share one static union so Lo-Res and Double Lo-Res reuse
 * woz_ascii_buf with 0 extra BSS bytes (A2-4132/A2-4142).  dlores_raw is
 * the full 1,600-byte subobject for whole-shadow clears (no out-of-bounds
 * access through the 800-byte fb/aux subobjects); main_fb avoids the
 * 'main' macro collision in host tests without preprocessor tricks.
 * The unused tail (offsets 1,600..1,943) stages the 65C02 Aux-Bank-0 copy
 * parameters, HUD rows, and the 88-byte Main Page-1 save area ($0180-$01D7)
 * so those helpers add 0 BSS bytes. */
static union woz_ascii_lores_shared {
    char ascii_buf[WOZ_ASCII_ROWS][WOZ_ASCII_COLS + 1];
    uint8_t fb[WOZ_ASCII_LORES_FB_BYTES];
    uint8_t dlores_raw[1600];
    struct { uint8_t aux[800]; uint8_t main_fb[800]; } dlores;
    struct {
        uint8_t shadow[1600];
        volatile uint8_t params[8];
        uint8_t row[40];
        volatile uint8_t row_main[40];
        uint8_t saved_p1[88];
    } bank0;
} woz_ascii_lores_shared;
#if defined(__GNUC__) || defined(__clang__)
static int g_lores __attribute__((unused)); /* 0 ascii, 1 lores, 2 dlores */
#else
static int g_lores;
#endif
#define woz_ascii_buf (woz_ascii_lores_shared.ascii_buf)
#define woz_lores_fb (woz_ascii_lores_shared.fb)
#define woz_dlores_raw (woz_ascii_lores_shared.dlores_raw)
#define woz_dlores_aux (woz_ascii_lores_shared.dlores.aux)
#define woz_dlores_main (woz_ascii_lores_shared.dlores.main_fb)

static void woz_ascii_line(int x0, int y0, int x1, int y1, char ch)
{
    int dx = x1 >= x0 ? x1 - x0 : x0 - x1;
    int dy = y1 >= y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx - dy, x = x0, y = y0;
    for (;;) {
        if (x >= 0 && x < WOZ_ASCII_COLS && y >= 0 && y < WOZ_ASCII_ROWS - 1)
            woz_ascii_buf[y][x] = ch;
        if (x == x1 && y == y1) break;
        { int e2 = 2 * err;
          if (e2 > -dy) { err -= dy; x += sx; }
          if (e2 < dx) { err += dx; y += sy; } }
    }
}
static int woz_ascii_init(void)
{
    int r, c;
    for (r = 0; r < WOZ_ASCII_ROWS; r++) {
        for (c = 0; c < WOZ_ASCII_COLS; c++) woz_ascii_buf[r][c] = ' ';
        woz_ascii_buf[r][WOZ_ASCII_COLS] = '\0';
    }
    return 0;
}
static void woz_ascii_begin(void) { (void)woz_ascii_init(); }
static void woz_ascii_draw_edge(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint8_t depth)
{
    woz_ascii_line(x0, y0, x1, y1, depth == 2 ? '#' : (depth == 0 ? '.' : '*'));
}
static void woz_ascii_draw_vertex(int16_t x, int16_t y, uint8_t depth)
{
    (void)depth;
    if (x >= 0 && x < WOZ_ASCII_COLS && y >= 0 && y < WOZ_ASCII_ROWS - 1)
        woz_ascii_buf[y][x] = '@';
}
static void woz_ascii_set_hud(const char *line)
{
    int c = 0;
    while (line[c] && c < WOZ_ASCII_COLS) { woz_ascii_buf[23][c] = line[c]; c++; }
    woz_ascii_buf[23][c] = '\0';
}
static int woz_ascii_end(void) { return 0; }
static void woz_ascii_shutdown(void) { }

static const woz_backend_t woz_ascii_backend = {
    "ascii", WOZ_ASCII_COLS, WOZ_ASCII_ROWS, 1, 1,
    woz_ascii_init, woz_ascii_begin, woz_ascii_draw_edge,
    woz_ascii_draw_vertex, woz_ascii_set_hud, woz_ascii_end,
    woz_ascii_shutdown
};
#endif

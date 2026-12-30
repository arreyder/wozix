/* woz_lores_host_test.c -- HOST/ASan/UBSan suite for woz_lores.h (A2-4117).
 * Covers the 24-row Apple //e address table, nibble preservation, all
 * 8 Bresenham octants + clipping, 4-line HUD, the 64-byte screen-hole
 * invariant (0/64 modified after clear + 128 lines + HUD), and the
 * softswitch save/restore sequence through an emulated $C0xx bus. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "woz_lores.h"

static int fails;
static int checks;
#define CHECK(c, m) do { checks++; if (!(c)) { \
    printf("FAIL %s (line %d)\n", m, __LINE__); fails++; } } while (0)

static int hole_offset(int block, int i)
{
    return 0x78 + block * 0x80 + i;
}

static uint8_t get_nibble(const uint8_t *page, int x, int y)
{
    uint8_t b = page[woz_lores_row_off[y >> 1] + x];
    return (uint8_t)((y & 1) ? (b >> 4) : (b & 0x0Fu));
}

static int count_pixels(const uint8_t *page, uint8_t color)
{
    int r, x, n = 0;
    for (r = 0; r < 20; ++r) {
        for (x = 0; x < 40; ++x) {
            uint8_t b = page[woz_lores_row_off[r] + x];
            if ((b & 0x0Fu) == (color & 0x0Fu)) n++;
            if ((b >> 4) == (color & 0x0Fu)) n++;
        }
    }
    return n;
}

static void fill_page_pattern(uint8_t *page, uint8_t holes[64])
{
    int i, b, j, n = 0;
    for (i = 0; i < 1024; ++i)
        page[i] = (uint8_t)(0xA5u ^ (uint8_t)i);
    for (b = 0; b < 8; ++b)
        for (j = 0; j < 8; ++j)
            holes[n++] = page[hole_offset(b, j)];
}

static int holes_match(const uint8_t *page, const uint8_t holes[64])
{
    int b, j, n = 0;
    for (b = 0; b < 8; ++b)
        for (j = 0; j < 8; ++j)
            if (page[hole_offset(b, j)] != holes[n++])
                return 0;
    return 1;
}

static void test_row_table(void)
{
    int r;
    static const uint16_t exact[24] = {
        0x000, 0x080, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380,
        0x028, 0x0A8, 0x128, 0x1A8, 0x228, 0x2A8, 0x328, 0x3A8,
        0x050, 0x0D0, 0x150, 0x1D0, 0x250, 0x2D0, 0x350, 0x3D0
    };
    for (r = 0; r < 24; ++r) {
        int formula = ((r & 7) * 0x80) + ((r >> 3) * 0x28);
        CHECK(woz_lores_row_off[r] == exact[r], "row table exact value");
        CHECK(woz_lores_row_off[r] == formula, "row table canonical formula");
        CHECK(woz_lores_row_off[r] + 40 <= 1024, "row fits page 1");
    }
    CHECK(woz_lores_row_off[0] == 0x000, "row0 offset");
    CHECK(woz_lores_row_off[8] == 0x028, "row8 offset");
    CHECK(woz_lores_row_off[16] == 0x050, "row16 offset");
    CHECK(woz_lores_row_off[23] == 0x3D0, "row23 offset");
}

static void test_clear_and_holes(void)
{
    uint8_t page[1024], holes[64], before[1024];
    int i, r, x, b, j;
    static const int hole_starts[8] = {
        0x078, 0x0F8, 0x178, 0x1F8, 0x278, 0x2F8, 0x378, 0x3F8
    };

    fill_page_pattern(page, holes);
    for (b = 0; b < 8; ++b) {
        for (j = 0; j < 8; ++j)
            CHECK(page[hole_starts[b] + j] == (uint8_t)(0xA5u ^ (uint8_t)(hole_starts[b] + j)),
                  "hole sentinel initialization");
    }
    memcpy(before, page, sizeof page);
    woz_lores_clear(page, 0x0A);
    for (r = 0; r < 20; ++r) {
        for (x = 0; x < 40; ++x)
            CHECK(page[woz_lores_row_off[r] + x] == 0xAA, "clear fills 20 rows");
    }
    for (r = 20; r < 24; ++r) {
        for (x = 0; x < 40; ++x)
            CHECK(page[woz_lores_row_off[r] + x] ==
                  before[woz_lores_row_off[r] + x], "clear preserves HUD rows");
    }
    CHECK(holes_match(page, holes), "clear preserves 8x8 screen holes");
    for (i = 0; i < 1024; ++i) {
        int is_hole = 0;
        for (b = 0; b < 8 && !is_hole; ++b)
            if (i >= hole_starts[b] && i < hole_starts[b] + 8)
                is_hole = 1;
        if (is_hole)
            CHECK(page[i] == before[i], "screen-hole byte unchanged by clear");
    }
    woz_lores_clear(page, 0xF5);
    CHECK(page[woz_lores_row_off[0]] == 0x55, "clear nibble mask");
    CHECK(holes_match(page, holes), "clear second color preserves holes");
}

static void test_plot_nibbles(void)
{
    uint8_t page[1024], holes[64], before[1024];
    int x, r;
    uint8_t c;

    fill_page_pattern(page, holes);
    /* Every byte of rows 0..19 starts as a known symmetric value; setting
     * even y (low nibble) must preserve high, and odd y (high) low. */
    for (r = 0; r < 20; ++r)
        for (x = 0; x < 40; ++x)
            page[woz_lores_row_off[r] + x] = (uint8_t)(0x50u | (uint8_t)x);

    for (r = 0; r < 20; ++r) {
        for (x = 0; x < 40; ++x) {
            uint8_t orig = page[woz_lores_row_off[r] + x];
            c = (uint8_t)((x + r) & 0x0Fu);
            woz_lores_plot(page, x, r * 2, c);
            CHECK((page[woz_lores_row_off[r] + x] & 0xF0u) == (orig & 0xF0u),
                  "even y preserves high nibble");
            CHECK((page[woz_lores_row_off[r] + x] & 0x0Fu) == c,
                  "even y sets low nibble");
            orig = page[woz_lores_row_off[r] + x];
            c = (uint8_t)((x + r + 7) & 0x0Fu);
            woz_lores_plot(page, x, r * 2 + 1, c);
            CHECK((page[woz_lores_row_off[r] + x] & 0x0Fu) == (orig & 0x0Fu),
                  "odd y preserves low nibble");
            CHECK((page[woz_lores_row_off[r] + x] >> 4) == c,
                  "odd y sets high nibble");
            CHECK(get_nibble(page, x, r * 2) == (uint8_t)((x + r) & 0x0Fu),
                  "get even pixel");
            CHECK(get_nibble(page, x, r * 2 + 1) == c, "get odd pixel");
        }
    }

    memcpy(before, page, sizeof page);
    woz_lores_plot(page, -1, 0, 9);
    woz_lores_plot(page, 40, 0, 9);
    woz_lores_plot(page, 0, -1, 9);
    woz_lores_plot(page, 0, 40, 9);
    woz_lores_plot(page, 1000, 1000, 9);
    CHECK(memcmp(before, page, sizeof page) == 0, "plot clips out of range");
    CHECK(holes_match(page, holes), "plot preserves screen holes");
}

static void test_lines(void)
{
    uint8_t page[1024], holes[64], before[1024];
    static const int dirs[12][2] = {
        {35, 20}, {35, 25}, {30, 35}, {20, 35}, {15, 35}, {10, 35},
        {5, 20}, {5, 15}, {10, 5}, {20, 5}, {25, 5}, {30, 5}
    };
    int i, n, dx, dy, want;

    fill_page_pattern(page, holes);
    for (i = 0; i < 12; ++i) {
        int x1 = dirs[i][0], y1 = dirs[i][1];
        woz_lores_clear(page, 0);
        woz_lores_line(page, 20, 20, x1, y1, 5);
        dx = x1 - 20; if (dx < 0) dx = -dx;
        dy = y1 - 20; if (dy < 0) dy = -dy;
        want = (dx > dy ? dx : dy) + 1;
        n = count_pixels(page, 5);
        CHECK(n == want, "Bresenham pixel count per octant");
        CHECK(get_nibble(page, 20, 20) == 5, "line start endpoint");
        CHECK(get_nibble(page, x1, y1) == 5, "line end endpoint");
    }
    /* Horizontal, vertical, single point. */
    woz_lores_clear(page, 0);
    woz_lores_line(page, 0, 10, 39, 10, 3);
    CHECK(count_pixels(page, 3) == 40, "horizontal line 40 pixels");
    for (i = 0; i < 40; ++i)
        CHECK(get_nibble(page, i, 10) == 3, "horizontal every pixel");
    woz_lores_clear(page, 0);
    woz_lores_line(page, 7, 0, 7, 39, 4);
    CHECK(count_pixels(page, 4) == 40, "vertical line 40 pixels");
    woz_lores_clear(page, 0);
    woz_lores_line(page, 12, 34, 12, 34, 6);
    CHECK(count_pixels(page, 6) == 1, "single-point line");
    CHECK(get_nibble(page, 12, 34) == 6, "single point position");

    /* Clipping: off-screen endpoints clipped to the viewport. */
    woz_lores_clear(page, 0);
    woz_lores_line(page, -10, 20, 50, 20, 7);
    CHECK(count_pixels(page, 7) == 40, "clipped horizontal 40 pixels");
    CHECK(get_nibble(page, 0, 20) == 7 && get_nibble(page, 39, 20) == 7,
          "clipped horizontal endpoints");
    woz_lores_clear(page, 0);
    woz_lores_line(page, 20, -10, 20, 50, 8);
    CHECK(count_pixels(page, 8) == 40, "clipped vertical 40 pixels");
    woz_lores_clear(page, 0);
    woz_lores_line(page, -10, -10, 50, 50, 9);
    CHECK(count_pixels(page, 9) == 40, "clipped diagonal 40 pixels");
    CHECK(get_nibble(page, 0, 0) == 9 && get_nibble(page, 39, 39) == 9,
          "clipped diagonal endpoints");
    woz_lores_clear(page, 0);
    woz_lores_line(page, 5, 5, 30, 15, 10);
    memcpy(before, page, sizeof page);
    woz_lores_line(page, -20, 0, -1, 10, 11);
    woz_lores_line(page, 40, 0, 100, 39, 12);
    woz_lores_line(page, 0, 40, 39, 100, 13);
    CHECK(memcmp(before, page, sizeof page) == 0, "fully outside lines clip away");

    /* Extreme coordinates stay safe and clipped (no 16-bit wrap loops). */
    woz_lores_clear(page, 0);
    woz_lores_line(page, -1000, 20, 1000, 20, 2);
    CHECK(count_pixels(page, 2) == 40, "wide clipped horizontal");
    woz_lores_clear(page, 0);
    woz_lores_line(page, 20, -1000, 20, 1000, 2);
    CHECK(count_pixels(page, 2) == 40, "wide clipped vertical");

    /* 128-line soak with screen-hole sentinels. */
    fill_page_pattern(page, holes);
    woz_lores_clear(page, 1);
    for (i = 0; i < 128; ++i) {
        int x0 = (i * 17) % 80 - 20;
        int y0 = (i * 23) % 80 - 20;
        int x1 = (i * 31 + 7) % 80 - 20;
        int y1 = (i * 13 + 11) % 80 - 20;
        woz_lores_line(page, x0, y0, x1, y1, (uint8_t)(i & 0x0Fu));
    }
    CHECK(holes_match(page, holes), "128 lines preserve 64 screen-hole bytes");
}

static void test_hud(void)
{
    uint8_t page[1024], holes[64], before[1024], saved[160];
    char line[41];
    int r, x, i;

    fill_page_pattern(page, holes);
    woz_lores_hud_row(page, 0, "WOZ LORES 40x40");
    woz_lores_hud_row(page, 1, "");
    woz_lores_hud_row(page, 2, (const char *)0);
    for (i = 0; i < 40; ++i)
        line[i] = (char)('A' + (i % 26));
    line[40] = '\0';
    woz_lores_hud_row(page, 3, line);
    for (x = 0; x < 40; ++x) {
        const char *t = "WOZ LORES 40x40";
        uint8_t want = x < (int)strlen(t) ? (uint8_t)((uint8_t)t[x] | 0x80u) : 0xA0u;
        CHECK(page[woz_lores_row_off[20] + x] == want, "HUD row 0 text/pad");
        CHECK(page[woz_lores_row_off[21] + x] == 0xA0, "HUD row 1 empty pad");
        CHECK(page[woz_lores_row_off[22] + x] == 0xA0, "HUD row 2 NULL pad");
        CHECK(page[woz_lores_row_off[23] + x] == (uint8_t)((uint8_t)line[x] | 0x80u),
              "HUD row 3 full 40 cols");
    }
    CHECK(holes_match(page, holes), "HUD preserves screen holes");

    memcpy(before, page, sizeof page);
    woz_lores_hud_row(page, -1, "ignored");
    woz_lores_hud_row(page, 4, "ignored");
    CHECK(memcmp(before, page, sizeof page) == 0, "invalid HUD rows ignored");

    woz_lores_hud_save(page, saved);
    woz_lores_hud_row(page, 0, "changed");
    woz_lores_hud_row(page, 3, "changed");
    woz_lores_hud_restore(page, saved);
    CHECK(memcmp(page, before, sizeof page) == 0, "HUD save/restore exact");
    CHECK(holes_match(page, holes), "HUD restore preserves holes");

    /* Full clear + 128 lines + 4-line HUD: 0/64 holes modified. */
    fill_page_pattern(page, holes);
    woz_lores_clear(page, 0x0F);
    for (i = 0; i < 128; ++i)
        woz_lores_line(page, (i * 19) % 60 - 10, (i * 7) % 60 - 10,
                       (i * 29) % 60 - 10, (i * 11) % 60 - 10,
                       (uint8_t)(i & 0x0Fu));
    woz_lores_hud_row(page, 0, "hud 0");
    woz_lores_hud_row(page, 1, "hud 1");
    woz_lores_hud_row(page, 2, "hud 2");
    woz_lores_hud_row(page, 3, "hud 3");
    CHECK(holes_match(page, holes), "full workload 0/64 screen-hole bytes modified");
    for (r = 0; r < 20; ++r)
        CHECK(woz_lores_row_off[r] + 39 < 1024, "graphics row stays in page");
}

static void test_blit(void)
{
    uint8_t page[1024], holes[64], fb[800], ref[1024], out[1024], holes2[64];
    uint8_t fb_pixels[800], before[1024];
    int r, x;

    /* Raw 20x40 shadow bytes -> page rows 0..19; HUD rows 20..23 and
     * all 64 screen-hole sentinels stay untouched. */
    fill_page_pattern(page, holes);
    for (r = 0; r < 20; ++r)
        for (x = 0; x < 40; ++x)
            fb[r * 40 + x] = (uint8_t)((r * 17 + x * 29 + 3) & 0xFF);
    woz_lores_hud_row(page, 0, "BLIT HUD ROW 0");
    woz_lores_hud_row(page, 3, "KEEP HUD ROW 3");
    memcpy(ref, page, sizeof page);
    woz_lores_blit(page, fb);
    for (r = 0; r < 20; ++r)
        for (x = 0; x < 40; ++x)
            CHECK(page[woz_lores_row_off[r] + x] == fb[r * 40 + x],
                  "blit copies shadow byte into graphics row");
    for (r = 20; r < 24; ++r)
        for (x = 0; x < 40; ++x)
            CHECK(page[woz_lores_row_off[r] + x] == ref[woz_lores_row_off[r] + x],
                  "blit preserves HUD rows 20..23");
    CHECK(holes_match(page, holes), "blit preserves 64 screen-hole bytes");

    /* Pixel parity: shadow built from the engine's own clear/plot/line
     * pixels blits to byte-identical rows as the direct engine page. */
    fill_page_pattern(ref, holes);
    fill_page_pattern(out, holes2);
    woz_lores_clear(ref, 0);
    woz_lores_line(ref, 3, 4, 33, 27, 9);
    woz_lores_line(ref, 39, 0, 0, 39, 14);
    woz_lores_plot(ref, 20, 10, 15);
    woz_lores_plot(ref, 7, 39, 2);
    for (r = 0; r < 20; ++r)
        for (x = 0; x < 40; ++x) {
            uint8_t lo = get_nibble(ref, x, r * 2);
            uint8_t hi = get_nibble(ref, x, r * 2 + 1);
            fb_pixels[r * 40 + x] = (uint8_t)(lo | (uint8_t)(hi << 4));
        }
    woz_lores_blit(out, fb_pixels);
    for (r = 0; r < 20; ++r)
        for (x = 0; x < 40; ++x)
            CHECK(out[woz_lores_row_off[r] + x] ==
                  ref[woz_lores_row_off[r] + x],
                  "blit pixel parity with plot/line");
    CHECK(holes_match(out, holes2), "blit pixel parity preserves holes");

    memcpy(before, out, sizeof out);
    woz_lores_blit((uint8_t *)0, fb_pixels);
    woz_lores_blit(out, (const uint8_t *)0);
    CHECK(memcmp(before, out, sizeof out) == 0, "blit NULL args ignored");
}

struct mock_bus {
    uint8_t text, mixed, page2, hires, col80;
    int nread;
    uint16_t raddr[16];
    int nwrite;
    uint16_t waddr[32];
    uint8_t wval[32];
};

static uint8_t mock_read(uint16_t addr, void *ctx)
{
    struct mock_bus *m = (struct mock_bus *)ctx;
    if (m->nread < 16) m->raddr[m->nread] = addr;
    m->nread++;
    switch (addr) {
    case 0xC01A: return m->text;
    case 0xC01B: return m->mixed;
    case 0xC01C: return m->page2;
    case 0xC01D: return m->hires;
    case 0xC01F: return m->col80;
    default: return 0xEE;
    }
}

static void mock_write(uint16_t addr, uint8_t value, void *ctx)
{
    struct mock_bus *m = (struct mock_bus *)ctx;
    if (m->nwrite < 32) {
        m->waddr[m->nwrite] = addr;
        m->wval[m->nwrite] = value;
    }
    m->nwrite++;
}

static void test_softswitches(void)
{
    struct mock_bus m;
    woz_lores_bus_t bus;
    woz_lores_saved_t st;
    int i;

    CHECK(woz_lores_is_local_console(0x80), "local console 0x80");
    CHECK(woz_lores_is_local_console(0x83), "local console 0x83");
    CHECK(!woz_lores_is_local_console(0x84), "0x84 not local console");
    CHECK(!woz_lores_is_local_console(0x85), "PTY first not local console");
    CHECK(!woz_lores_is_local_console(0x8D), "PTY last not local console");
    CHECK(!woz_lores_fdstat_is_local_console(0x00), "file fd not console");

    bus.read = mock_read;
    bus.write = mock_write;
    bus.ctx = &m;
    memset(&m, 0, sizeof m);
    m.text = 1; m.mixed = 0; m.page2 = 0; m.hires = 0; m.col80 = 0;
    woz_lores_enter_bus(&st, &bus);
    CHECK(st.text == 1 && st.mixed == 0 && st.page2 == 0 &&
          st.hires == 0 && st.col80 == 0, "enter saves all 5 softswitches");
    CHECK(m.nread == 5, "enter reads 5 softswitches");
    CHECK(m.raddr[0] == 0xC01A && m.raddr[1] == 0xC01B &&
          m.raddr[2] == 0xC01C && m.raddr[3] == 0xC01D &&
          m.raddr[4] == 0xC01F, "enter read order");
    CHECK(m.nwrite == 4, "enter writes 4 softswitches");
    CHECK(m.waddr[0] == 0xC00C && m.waddr[1] == 0xC054 &&
          m.waddr[2] == 0xC053 && m.waddr[3] == 0xC050,
          "enter switch sequence 80COLOFF/PAGE1/MIXSET/TXTCLR");
    CHECK(m.wval[0] == 0 && m.wval[1] == 0 && m.wval[2] == 0 && m.wval[3] == 0,
          "softswitch writes zero data byte");

    m.nwrite = 0;
    memset(m.waddr, 0, sizeof m.waddr);
    woz_lores_leave_bus(&st, &bus);
    CHECK(m.nwrite == 3, "leave 0/0/0 writes 3 switches");
    CHECK(m.waddr[0] == 0xC051 && m.waddr[1] == 0xC052 && m.waddr[2] == 0xC054,
          "leave restores text/mixclr/page1");
    CHECK(m.waddr[3] == 0 && m.waddr[4] == 0, "leave no extra writes");

    /* Real Apple //e $C01A-$C01F softswitch reads report state in bit 7
     * (0x80); bits 0..6 carry the last key / floating bus (e.g. 0x20). */
    memset(&m, 0, sizeof m);
    m.text = 0x20; m.mixed = 0xA0; m.page2 = 0xA0; m.hires = 0xA0; m.col80 = 0xA0;
    woz_lores_enter_bus(&st, &bus);
    CHECK(st.text == 0x20 && st.mixed == 0xA0 && st.page2 == 0xA0 &&
          st.hires == 0xA0 && st.col80 == 0xA0, "enter saves alternate state");
    m.nwrite = 0;
    woz_lores_leave_bus(&st, &bus);
    CHECK(m.nwrite == 4, "leave 1/1/1 writes 4 switches");
    CHECK(m.waddr[0] == 0xC051 && m.waddr[1] == 0xC053 &&
          m.waddr[2] == 0xC055 && m.waddr[3] == 0xC00D,
          "leave restores text/mixset/page2/80col");

    /* Floating-bus non-zero low bits (0x20) with bit 7 clear MUST restore OFF. */
    memset(&m, 0, sizeof m);
    m.text = 0xA0; m.mixed = 0x20; m.page2 = 0x20; m.hires = 0x20; m.col80 = 0x20;
    woz_lores_enter_bus(&st, &bus);
    m.nwrite = 0;
    woz_lores_leave_bus(&st, &bus);
    CHECK(m.nwrite == 3, "leave floating-bus 0x20 writes 3 switches");
    CHECK(m.waddr[0] == 0xC051 && m.waddr[1] == 0xC052 && m.waddr[2] == 0xC054,
          "leave floating-bus 0x20 restores text/mixclr/page1");

    for (i = 0; i < 8; ++i) {
        int want_mixed = (i >> 1) & 1;
        int want_page2 = (i >> 2) & 1;
        int want_col80 = (i >> 1) & 1;
        memset(&m, 0, sizeof m);
        m.text  = (uint8_t)(((i & 1) ? 0x80u : 0x00u) | 0x20u);
        m.mixed = (uint8_t)((want_mixed ? 0x80u : 0x00u) | 0x20u);
        m.page2 = (uint8_t)((want_page2 ? 0x80u : 0x00u) | 0x20u);
        m.hires = (uint8_t)(((i & 1) ? 0x80u : 0x00u) | 0x20u);
        m.col80 = (uint8_t)((want_col80 ? 0x80u : 0x00u) | 0x20u);
        woz_lores_enter_bus(&st, &bus);
        m.nwrite = 0;
        woz_lores_leave_bus(&st, &bus);
        CHECK(m.nwrite == (want_col80 ? 4 : 3), "leave write count by col80");
        CHECK(m.waddr[0] == 0xC051, "leave begins with TXTSET");
        CHECK(m.waddr[1] == (want_mixed ? 0xC053 : 0xC052), "leave mixed restore");
        CHECK(m.waddr[2] == (want_page2 ? 0xC055 : 0xC054), "leave page restore");
        if (want_col80)
            CHECK(m.waddr[3] == 0xC00D, "leave 80COLON only when set");
    }
}

int main(void)
{
    test_row_table();
    test_clear_and_holes();
    test_plot_nibbles();
    test_lines();
    test_hud();
    test_blit();
    test_softswitches();
    if (fails) {
        printf("WOZ_LORES_HOST FAIL checks=%d failures=%d\n", checks, fails);
        return 1;
    }
    printf("WOZ_LORES_HOST PASS checks=%d\n", checks);
    return 0;
}

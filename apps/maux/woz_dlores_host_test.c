/* woz_dlores_host_test.c -- HOST contract tests for A2-4142 Double Lo-Res.
 * Verifies the 16-color Aux/Main interleave, softswitch save/restore with
 * floating-bus masking, Main+Aux screen-hole preservation, 80-col HUD
 * byte interleave, blit/shutdown, and the 0-extra-BSS union aliasing.
 * Build: gcc -std=gnu99 -O2 -Wall -Wextra -Werror [-fsanitize=...]
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "wozcube_dlores.h"

static int fails, checks;
#define CHECK(c, msg) do { \
    ++checks; \
    if (!(c)) { ++fails; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

typedef struct {
    uint16_t raddr[16], waddr[32];
    int nr, nw;
    uint8_t rvals[5];
} mock_t;

static uint8_t mock_read(uint16_t addr, void *ctx)
{
    mock_t *m = (mock_t *)ctx;
    if (m->nr < 16) m->raddr[m->nr] = addr;
    return m->nr < 5 ? m->rvals[m->nr++] : 0x20u;
}

static void mock_write(uint16_t addr, uint8_t val, void *ctx)
{
    mock_t *m = (mock_t *)ctx;
    (void)val;
    if (m->nw < 32) m->waddr[m->nw] = addr;
    ++m->nw;
}

static void test_colors(void)
{
    static const uint8_t main_c[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    int i;
    for (i = 0; i < 16; ++i) {
        uint8_t a = woz_dlores_aux_color_for(main_c[i]);
        CHECK(a == woz_dlores_aux_color[main_c[i]], "aux LUT direct");
        CHECK(woz_dlores_aux_to_main_color(a) == main_c[i], "aux->main ror1 roundtrip");
    }
    CHECK(sizeof(woz_ascii_lores_shared) == 1944u, "shared union stays 1944 B");
    CHECK(offsetof(union woz_ascii_lores_shared, dlores.aux) == 0, "aux aliases union base");
    CHECK(offsetof(union woz_ascii_lores_shared, dlores.main_fb) == 800, "main_fb offset 800");
    CHECK(offsetof(union woz_ascii_lores_shared, dlores_raw) == 0 &&
          sizeof(((union woz_ascii_lores_shared *)0)->dlores_raw) == 1600u,
          "dlores_raw is the 1600 B whole-shadow subobject at offset 0");
    CHECK(sizeof(((union woz_ascii_lores_shared *)0)->dlores) == 1600u, "shadow 1600 B <= 1944");
    CHECK((const uint8_t *)woz_dlores_aux == (const uint8_t *)woz_lores_fb, "aux aliases fb");
    CHECK((const uint8_t *)woz_dlores_main ==
          (const uint8_t *)woz_dlores_raw + 800, "main_fb aliases upper half of dlores_raw");
    CHECK((const uint8_t *)woz_dlores_raw == (const uint8_t *)woz_dlores_aux &&
          (const uint8_t *)woz_dlores_raw + 800 ==
          (const uint8_t *)woz_dlores_main,
          "raw 1600 B overlays aux + main_fb via in-bounds subobjects");
    /* The 65C02 Bank-0 helper's top-level asm addresses the union tail at
     * fixed offsets (+1600 params, +1608/+1648 HUD staging rows); pin them. */
    CHECK(offsetof(union woz_ascii_lores_shared, bank0.params) == 1600u,
          "bank0 params offset 1600 (asm +1600)");
    CHECK(offsetof(union woz_ascii_lores_shared, bank0.row) == 1608u,
          "bank0 HUD Aux row offset 1608");
    CHECK(offsetof(union woz_ascii_lores_shared, bank0.row_main) == 1648u,
          "bank0 HUD Main row offset 1648");
    CHECK(offsetof(union woz_ascii_lores_shared, bank0.saved_p1) == 1688u,
          "bank0 Main page-1 save area offset 1688 (88 B to 1775)");
    CHECK(sizeof(((union woz_ascii_lores_shared *)0)->bank0.saved_p1) == 88u,
          "bank0 Main page-1 save area is 88 bytes ($0180-$01D7)");
    CHECK(offsetof(union woz_ascii_lores_shared, bank0.saved_p1) +
          sizeof(((union woz_ascii_lores_shared *)0)->bank0.saved_p1) == 1776u &&
          1776u <= sizeof(woz_ascii_lores_shared),
          "bank0 staging/save fits inside 1944 B union tail (0 extra BSS)");
}

static void test_softswitches(void)
{
    woz_dlores_saved_t st;
    woz_dlores_bus_t bus;
    mock_t m;
    static const uint16_t enter_wr[6] = {0xC00D,0xC05E,0xC054,0xC056,0xC053,0xC050};
    int k, i;

    memset(&m, 0, sizeof m);
    m.rvals[0] = 0x20; m.rvals[1] = 0xA0; m.rvals[2] = 0x80;
    m.rvals[3] = 0x20; m.rvals[4] = 0xFF;
    bus.read = mock_read; bus.write = mock_write; bus.ctx = &m;
    memset(&st, 0x55, sizeof st);
    woz_dlores_enter_bus(&st, &bus);
    CHECK(m.nr == 5 && m.raddr[0] == 0xC01A && m.raddr[1] == 0xC01B &&
          m.raddr[2] == 0xC01C && m.raddr[3] == 0xC01D && m.raddr[4] == 0xC01F,
          "save reads C01A/C01B/C01C/C01D/C01F in order");
    CHECK(st.text == 0x00 && st.mixed == 0x80 && st.page2 == 0x80 &&
          st.hires == 0x00 && st.col80 == 0x80,
          "saved status bytes masked &0x80 (floating bits dropped)");
    CHECK(m.nw == 6, "enter writes 6 softswitches");
    for (i = 0; i < 6; ++i)
        CHECK(m.waddr[i] == enter_wr[i], "enter write order C00D,C05E,C054,C056,C053,C050");

    memset(&m, 0, sizeof m);
    m.nw = 0;
    woz_dlores_leave_bus(&st, &bus);
    CHECK(m.nw == 6, "leave writes 6 softswitches");
    CHECK(m.waddr[0] == 0xC05F && m.waddr[1] == 0xC051, "leave DHIRESOFF then TXTSET");
    CHECK(m.waddr[2] == 0xC053 && m.waddr[3] == 0xC055 &&
          m.waddr[4] == 0xC056 && m.waddr[5] == 0xC00D,
          "leave restores mixed/page2/hires/80col from saved bits");

    /* Exhaustive 32 patterns: every saved bit combination restores exact switches. */
    for (k = 0; k < 32; ++k) {
        int bit;
        memset(&m, 0, sizeof m);
        for (bit = 0; bit < 5; ++bit)
            m.rvals[bit] = (k & (1 << bit)) ? 0xA0u : 0x20u;
        woz_dlores_enter_bus(&st, &bus);
        CHECK((st.text >> 7) == (k & 1) && (st.mixed >> 7) == ((k >> 1) & 1) &&
              (st.page2 >> 7) == ((k >> 2) & 1) &&
              (st.hires >> 7) == ((k >> 3) & 1) &&
              (st.col80 >> 7) == ((k >> 4) & 1), "5-bit masked save");
        m.nw = 0;
        woz_dlores_leave_bus(&st, &bus);
        CHECK(m.waddr[2] == ((k & 2) ? 0xC053 : 0xC052), "mixed restore");
        CHECK(m.waddr[3] == ((k & 4) ? 0xC055 : 0xC054), "page2 restore");
        CHECK(m.waddr[4] == ((k & 8) ? 0xC057 : 0xC056), "hires restore");
        CHECK(m.waddr[5] == ((k & 16) ? 0xC00D : 0xC00C), "80col restore");
    }
    memset(&m, 0, sizeof m);
    woz_dlores_enter_bus(NULL, &bus);
    woz_dlores_enter_bus(&st, NULL);
    woz_dlores_leave_bus(NULL, &bus);
    CHECK(m.nr == 0 && m.nw == 0, "NULL bus/state fail safe");
}

static void test_pixels_hud_blit_holes(void)
{
    int x, r, i;
    uint8_t *ap = (uint8_t *)woz_dlores_host_aux;
    uint8_t *mp = (uint8_t *)woz_dlores_host_main;
    uint8_t shadow_aux[800], shadow_main[800];

    g_lores = 2;
    wozcube_color_begin();
    CHECK(woz_dlores_aux[0] == 0 && woz_dlores_aux[799] == 0 &&
          woz_dlores_main[0] == 0 && woz_dlores_main[799] == 0,
          "begin clears both 800-B shadows");

    /* Even screen x writes ONLY Aux with ror1 color; odd x ONLY Main. */
    wozcube_color_plot(0, 0, 5, 1);
    CHECK(woz_dlores_aux[0] == woz_dlores_aux_color_for(5) && woz_dlores_main[0] == 0,
          "even x=0 -> Aux low nibble ror1(5)");
    wozcube_color_plot(1, 0, 5, 1);
    CHECK(woz_dlores_main[0] == 5u && woz_dlores_aux[0] == woz_dlores_aux_color_for(5),
          "odd x=1 -> Main low nibble standard(5)");
    wozcube_color_plot(78, 39, 14, 1);
    CHECK(woz_dlores_aux[799] == (uint8_t)(woz_dlores_aux_color_for(14) << 4) &&
          woz_dlores_main[799] == 0, "even x=78,y=39 -> Aux high nibble ror1(14)");
    wozcube_color_plot(79, 39, 14, 1);
    CHECK(woz_dlores_main[799] == (uint8_t)(14u << 4), "odd x=79,y=39 -> Main high nibble standard(14)");
    wozcube_color_plot(0, 1, 3, 1);
    CHECK(woz_dlores_aux[0] == (uint8_t)((woz_dlores_aux_color_for(3) << 4) |
                                         woz_dlores_aux_color_for(5)),
          "y odd updates Aux high nibble, low preserved");
    wozcube_color_plot(1, 1, 3, 1);
    CHECK(woz_dlores_main[0] == (uint8_t)((3u << 4) | 5u), "y odd updates Main high nibble, low preserved");

    /* Every one of 16 colors: decode roundtrip at unique even x (Aux). */
    for (i = 0; i < 16; ++i) {
        uint8_t nib = woz_dlores_aux_color_for((uint8_t)i);
        CHECK(woz_dlores_aux_to_main_color(nib) == (uint8_t)i,
              "16-color aux nibble visual roundtrip");
    }

    /* HUD rows 20..23 byte interleave: even col Aux, odd col Main, 0xA0 pad. */
    woz_dlores_host_init_pages();
    woz_dlores_hud_row(ap, mp, 0, "HUD LINE");
    for (i = 0; i < 40; ++i) {
        uint8_t c0 = i < 4 ? (uint8_t)("HUD LINE"[2*i] | 0x80u) : 0xA0u;
        uint8_t c1 = i < 4 ? (uint8_t)("HUD LINE"[2*i+1] | 0x80u) : 0xA0u;
        CHECK(ap[woz_lores_row_off[20] + i] == c0, "HUD even col byte in Aux");
        CHECK(mp[woz_lores_row_off[20] + i] == c1, "HUD odd col byte in Main");
    }
    woz_dlores_hud_row(ap, mp, 3, "END");
    CHECK(ap[woz_lores_row_off[23]] == (uint8_t)('E' | 0x80u) &&
          mp[woz_lores_row_off[23]] == (uint8_t)('N' | 0x80u), "HUD row 3 maps screen row 23");
    CHECK(woz_dlores_host_holes_intact(), "HUD preserves 64 holes in both banks");

    /* Blit copies rows 0..19 from both shadows, leaves rows 20..23 + holes. */
    woz_dlores_host_init_pages();
    woz_dlores_hud_row(ap, mp, 0, "KEEP HUD");
    for (r = 0; r < 800; ++r) {
        woz_dlores_aux[r] = (uint8_t)(r * 7 + 1);
        woz_dlores_main[r] = (uint8_t)(r * 13 + 3);
    }
    woz_dlores_blit(ap, mp, woz_dlores_aux, woz_dlores_main);
    for (r = 0; r < 20; ++r) {
        int off = woz_lores_row_off[r];
        for (x = 0; x < 40; ++x) {
            CHECK(ap[off + x] == woz_dlores_aux[r*40 + x], "Aux blit row content");
            CHECK(mp[off + x] == woz_dlores_main[r*40 + x], "Main blit row content");
        }
    }
    CHECK(ap[woz_lores_row_off[20]] == (uint8_t)('K' | 0x80u) &&
          mp[woz_lores_row_off[20]] == (uint8_t)('E' | 0x80u),
          "blit leaves HUD row 20 untouched");
    CHECK(woz_dlores_host_holes_intact(), "blit preserves 64 holes in both banks");

    /* Direct shadow covers all 1600 bytes and is aliased in union. */
    memcpy(shadow_aux, woz_dlores_aux, 800);
    memcpy(shadow_main, woz_dlores_main, 800);
    CHECK(memcmp(shadow_aux, woz_ascii_lores_shared.dlores.aux, 800) == 0 &&
          memcmp(shadow_main, woz_ascii_lores_shared.dlores.main_fb, 800) == 0,
          "shadow banks are union fields (0 extra BSS)");
    CHECK(memcmp(shadow_aux, woz_ascii_lores_shared.dlores_raw, 800) == 0 &&
          memcmp(shadow_main, woz_ascii_lores_shared.dlores_raw + 800, 800) == 0,
          "dlores_raw aliases both 800 B shadow banks in bounds");
}

int main(void)
{
    (void)woz_advance;
    CHECK(woz_lores_is_local_console(0x80u) && woz_lores_is_local_console(0x83u),
          "host guard accepts local console kinds 0x80..0x83");
    CHECK(!woz_lores_is_local_console(0x85u) && !woz_lores_is_local_console(0x8Du) &&
          !woz_lores_is_local_console(0x84u) && !woz_lores_is_local_console(0x7Fu),
          "host guard rejects PTY/unrelated fd kinds");
    test_colors();
    test_softswitches();
    test_pixels_hud_blit_holes();
    printf("WOZ_DLORES_HOST %s checks=%d\n", fails ? "FAIL" : "PASS", checks);
    return fails ? 1 : 0;
}

/* woz_dhgr_host_test.c -- host ASan/UBSan oracle for woz_dhgr.h (A2-4331).
 * Checks every mono boundary, all 16 colours x 4 horizontal phases, exact
 * bar byte patterns vs apps/video/dhgr.s / dhgrcolour.go order, zero writes
 * to 512 Main + 512 Aux holes across all modes and 32-frame cube/torus32,
 * fail-closed EOPNOTSUPP/zero-bus-access when kernel DHGR cap absent, and
 * exact enter/leave softswitch address sequences for saved80/col80 = 0/0x80. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "woz_dhgr.h"

static int fails;
#define CK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t g_main[WOZ_DHGR_BYTES], g_aux[WOZ_DHGR_BYTES];
static woz_dhgr_t D = { g_main, g_aux };

static void get_xy(const woz_dhgr_t *d, int x, int y, int *on)
{
    int b = x / 7, bit = x % 7;
    uint16_t off = (uint16_t)(woz_dhgr_row_off[y] + b / 2);
    uint8_t v = (b & 1) ? d->main[off] : d->aux[off];
    *on = (v >> bit) & 1;
}

static int decode_color(const woz_dhgr_t *d, int x, int y)
{
    int g = x / 7, j = x % 7, bit, c = 0;
    uint16_t row = woz_dhgr_row_off[y];
    for (bit = 0; bit < 4; ++bit) {
        int pb = j * 4 + bit, lane = pb / 7, b = pb % 7;
        uint16_t off = (uint16_t)(row + 2 * g + (lane >= 2 ? 1 : 0));
        uint8_t v = (lane == 0 || lane == 2) ? d->aux[off] : d->main[off];
        if (v & (1u << b)) c |= 1 << (3 - bit);
    }
    return c;
}

static void init_holes(void)
{
    woz_dhgr_hole_init_bank(g_main, 0x00);
    woz_dhgr_hole_init_bank(g_aux, 0x00);
}

static void check_holes(const char *tag)
{
    CK(woz_dhgr_holes_intact_bank(g_main), "%s: Main holes mutated", tag);
    CK(woz_dhgr_holes_intact_bank(g_aux), "%s: Aux holes mutated", tag);
}

typedef struct {
    int reads;
    int writes;
    uint16_t read_addr[8];
    uint16_t write_addr[16];
    uint8_t write_val[16];
    uint8_t store80; /* RD80STORE ($C018): 0x00 or 0x80 */
    uint8_t col80;   /* RD80COL ($C01F): 0x00 or 0x80 */
} mock_bus_t;

static uint8_t mock_read(uint16_t a, void *ctx)
{
    mock_bus_t *m = (mock_bus_t *)ctx;
    if (m->reads < (int)(sizeof(m->read_addr) / sizeof(m->read_addr[0])))
        m->read_addr[m->reads] = a;
    m->reads++;
    if (a == 0xC018u) return m->store80;
    if (a == 0xC01Fu) return m->col80;
    return 0u;
}

static void mock_write(uint16_t a, uint8_t v, void *ctx)
{
    mock_bus_t *m = (mock_bus_t *)ctx;
    if (m->writes < (int)(sizeof(m->write_addr) / sizeof(m->write_addr[0]))) {
        m->write_addr[m->writes] = a;
        m->write_val[m->writes] = v;
    }
    m->writes++;
}

static void mock_reset(mock_bus_t *m) { memset(m, 0, sizeof(*m)); }

int main(void)
{
    int y, x, c, ph, i;
    static const int bx[] = {0, 6, 7, 13, 14, 255, 256, 279, 280, 558, 559};
    static const int by[] = {0, 1, 63, 64, 127, 128, 191};
    static const uint8_t pat[16][4] = {
        {0x00,0x00,0x00,0x00},{0x08,0x11,0x22,0x44},{0x44,0x08,0x11,0x22},{0x4C,0x19,0x33,0x66},
        {0x22,0x44,0x08,0x11},{0x2A,0x55,0x2A,0x55},{0x66,0x4C,0x19,0x33},{0x6E,0x5D,0x3B,0x77},
        {0x11,0x22,0x44,0x08},{0x19,0x33,0x66,0x4C},{0x55,0x2A,0x55,0x2A},{0x5D,0x3B,0x77,0x6E},
        {0x33,0x66,0x4C,0x19},{0x3B,0x77,0x6E,0x5D},{0x77,0x6E,0x5D,0x3B},{0x7F,0x7F,0x7F,0x7F}};

    CK(memcmp(woz_dhgr_color_pat, pat, sizeof(pat)) == 0, "color pat table mismatch vs dhgr.s");
    /* 1. Mono boundary mapping */
    for (i = 0; i < (int)(sizeof(by)/sizeof(by[0])); ++i) {
        for (int k = 0; k < (int)(sizeof(bx)/sizeof(bx[0])); ++k) {
            int xx = bx[k], yy = by[i], b = xx / 7, bit = xx % 7;
            uint16_t off = (uint16_t)(woz_dhgr_row_off[yy] + b / 2);
            init_holes();
            CK(woz_dhgr_putpixel_mono(&D, xx, yy, 1) == 0, "mono set %d,%d", xx, yy);
            if ((b & 1) == 0) {
                CK((g_aux[off] & (1u << bit)) != 0, "aux mono %d,%d", xx, yy);
                CK(g_main[off] == 0, "main untouched %d,%d", xx, yy);
            } else {
                CK((g_main[off] & (1u << bit)) != 0, "main mono %d,%d", xx, yy);
                CK(g_aux[off] == 0, "aux untouched %d,%d", xx, yy);
            }
            CK((g_main[off] & 0x80) == 0 && (g_aux[off] & 0x80) == 0, "bit7 nonzero");
            check_holes("mono set");
            {
                int on = -1;
                get_xy(&D, xx, yy, &on);
                CK(on == 1, "readback mono %d,%d", xx, yy);
            }
            CK(woz_dhgr_putpixel_mono(&D, xx, yy, 0) == 0, "mono clear");
            CK((((b & 1) ? g_main[off] : g_aux[off]) & (1u << bit)) == 0, "mono erase");
            check_holes("mono clear");
        }
    }
    /* OOB rejection, no buffer mutation */
    {
        uint8_t mcopy[WOZ_DHGR_BYTES], acopy[WOZ_DHGR_BYTES];
        init_holes(); memcpy(mcopy, g_main, sizeof(mcopy)); memcpy(acopy, g_aux, sizeof(acopy));
        CK(woz_dhgr_putpixel_mono(&D, -1, 0, 1) == -WOZ_DHGR_EINVAL, "oob x<0");
        CK(woz_dhgr_putpixel_mono(&D, 560, 0, 1) == -WOZ_DHGR_EINVAL, "oob x=560");
        CK(woz_dhgr_putpixel_mono(&D, 0, -1, 1) == -WOZ_DHGR_EINVAL, "oob y<0");
        CK(woz_dhgr_putpixel_mono(&D, 0, 192, 1) == -WOZ_DHGR_EINVAL, "oob y=192");
        CK(woz_dhgr_putpixel_color16(&D, 140, 0, 0) == -WOZ_DHGR_EINVAL, "oob color x");
        CK(woz_dhgr_putpixel_color16(&D, 0, 192, 0) == -WOZ_DHGR_EINVAL, "oob color y");
        CK(woz_dhgr_putpixel_color16(&D, 0, 0, 16) == -WOZ_DHGR_EINVAL, "oob color c");
        CK(memcmp(mcopy, g_main, sizeof(mcopy)) == 0 && memcmp(acopy, g_aux, sizeof(acopy)) == 0, "OOB mutated buffers");
        CK(woz_dhgr_clear(NULL) == -WOZ_DHGR_EINVAL, "null clear");
        woz_dhgr_t bad = { NULL, g_aux };
        CK(woz_dhgr_clear(&bad) == -WOZ_DHGR_EINVAL, "null main");
    }
    /* 2. Color16 per-pixel mapping: all 16 colors x all 4 x%4 phases */
    for (c = 0; c < 16; ++c) {
        for (ph = 0; ph < 4; ++ph) {
            int xx = (ph < 4) ? (ph == 0 ? 0 : (ph == 1 ? 1 : (ph == 2 ? 2 : 3))) : 0;
            xx += 4 * ((c + ph) % 35);
            if (xx >= 140) xx = ph + 4 * ((c + ph) % 34);
            if (xx >= 140) xx = ph;
            init_holes();
            CK(woz_dhgr_putpixel_color16(&D, xx, 5, c) == 0, "color set c=%d x=%d", c, xx);
            CK(decode_color(&D, xx, 5) == c, "decode c=%d x=%d got=%d", c, xx, decode_color(&D, xx, 5));
            CK((g_main[woz_dhgr_row_off[5]] & 0x80) == 0, "color bit7");
            check_holes("color set");
            CK(woz_dhgr_putpixel_color16(&D, xx, 5, 0) == 0, "color clear");
            CK(decode_color(&D, xx, 5) == 0, "color clear decode c=%d x=%d", c, xx);
        }
    }
    /* 3. Exact color16 bars bytes for all rows */
    init_holes();
    CK(woz_dhgr_pattern_color16_bars(&D) == 0, "bars rc");
    check_holes("color16 bars");
    for (y = 0; y < 192; ++y) {
        uint16_t row = woz_dhgr_row_off[y];
        for (x = 0; x < 20; ++x) {
            int cc = (4 * x) / 5;
            uint16_t off = (uint16_t)(row + 2 * x);
            CK(g_aux[off] == pat[cc][0] && g_main[off] == pat[cc][1] &&
               g_aux[off + 1] == pat[cc][2] && g_main[off + 1] == pat[cc][3],
               "bars bytes y=%d g=%d c=%d", y, x, cc);
            for (int j = 0; j < 7; ++j)
                CK(decode_color(&D, x * 7 + j, y) == cc, "bar decode y=%d g=%d j=%d", y, x, j);
        }
    }
    /* 4. Mono alternating pattern + line clipping/Bresenham */
    init_holes();
    CK(woz_dhgr_pattern_mono_alt(&D) == 0, "mono alt rc");
    check_holes("mono alt");
    for (y = 0; y < 192; y += 37) {
        uint16_t row = woz_dhgr_row_off[y];
        for (i = 0; i < 40; ++i) {
            int odd = (i + y) & 1;
            CK(g_aux[row + i] == (odd ? 0x2A : 0x55), "alt aux y=%d i=%d", y, i);
            CK(g_main[row + i] == (odd ? 0x55 : 0x2A), "alt main y=%d i=%d", y, i);
        }
    }
    init_holes();
    CK(woz_dhgr_clear(&D) == 0, "line clear");
    CK(woz_dhgr_line_mono(&D, -50, 10, 100, 10) == 0, "clipped line");
    check_holes("line");
    {
        int on = 0; get_xy(&D, 0, 10, &on); CK(on == 1, "line start pixel");
        get_xy(&D, 100, 10, &on); CK(on == 1, "line end pixel");
        get_xy(&D, 101, 10, &on); CK(on == 0, "line past end");
    }
    /* 5. 32-frame cube + torus32 rotations: holes intact, deterministic non-empty */
    {
        uint32_t cube_crc[32], tor_crc[32];
        uint8_t ax = 0, ay = 0, az = 0;
        for (i = 0; i < 32; ++i) {
            init_holes();
            CK(woz_dhgr_wireframe_mesh(&D, WOZ_DHGR_MESH_CUBE, ax, ay, az) == 0, "cube frame %d", i);
            check_holes("cube");
            cube_crc[i] = woz_dhgr_crc32_visible_bank(g_main) ^ (woz_dhgr_crc32_visible_bank(g_aux) << 1);
            CK(cube_crc[i] != 0, "cube empty frame %d", i);
            ax = (uint8_t)(ax + 7); ay = (uint8_t)(ay + 11); az = (uint8_t)(az + 3);
        }
        ax = 0; ay = 0; az = 0;
        for (i = 0; i < 32; ++i) {
            init_holes();
            CK(woz_dhgr_wireframe_mesh(&D, WOZ_DHGR_MESH_TORUS32, ax, ay, az) == 0, "torus frame %d", i);
            check_holes("torus32");
            tor_crc[i] = woz_dhgr_crc32_visible_bank(g_main) ^ (woz_dhgr_crc32_visible_bank(g_aux) << 1);
            CK(tor_crc[i] != 0, "torus empty frame %d", i);
            ax = (uint8_t)(ax + 5); ay = (uint8_t)(ay + 9); az = (uint8_t)(az + 2);
        }
        CK(woz_dhgr_wireframe_mesh(&D, 1, 0, 0, 0) == -WOZ_DHGR_EINVAL, "invalid mesh");
        /* deterministic repeat */
        init_holes();
        CK(woz_dhgr_wireframe_mesh(&D, WOZ_DHGR_MESH_TORUS32, (uint8_t)(5*31), (uint8_t)(9*31), (uint8_t)(2*31)) == 0, "torus repeat");
        check_holes("torus repeat");
        CK((woz_dhgr_crc32_visible_bank(g_main) ^ (woz_dhgr_crc32_visible_bank(g_aux) << 1)) == tor_crc[31], "torus deterministic");
    }
    /* 6. Fail-closed capability + exact softswitch address sequences */
    {
        woz_dhgr_caps_t caps;
        woz_dhgr_saved_t st;
        mock_bus_t mock;
        woz_dhgr_bus_t bus = { mock_read, mock_write, &mock };
        woz_dhgr_bus_t bus_no_read = { NULL, mock_write, &mock };
        static const uint16_t enter_addrs[7] = {
            0xC054u, 0xC000u, 0xC057u, 0xC00Du, 0xC05Eu, 0xC050u, 0xC052u
        };
        static const uint16_t leave_addrs_00[8] = {
            0xC054u, 0xC000u, 0xC05Fu, 0xC051u, 0xC052u, 0xC056u, 0xC00Cu, 0xC000u
        };
        static const uint16_t leave_addrs_11[8] = {
            0xC054u, 0xC000u, 0xC05Fu, 0xC051u, 0xC052u, 0xC056u, 0xC00Du, 0xC001u
        };
        int rc, k;
        mock_reset(&mock);
        unsetenv(WOZ_DHGR_PROFILE1_ENV);
        rc = woz_dhgr_probe_caps(&caps);
        CK(rc == -WOZ_DHGR_EOPNOTSUPP, "default host probe rc=%d", rc);
        CK(!woz_dhgr_caps_ok(&caps), "default caps ok");
        memset(&caps, 0, sizeof(caps));
        caps.enhanced_iie = 1; caps.aux0_80col = 1; /* missing kernel_dhgr */
        mock_reset(&mock);
        CK(woz_dhgr_enter_bus(&st, &caps, &bus) == -WOZ_DHGR_EOPNOTSUPP, "missing kernel cap rc");
        CK(mock.writes == 0 && mock.reads == 0, "switch access without kernel cap: writes=%d reads=%d",
           mock.writes, mock.reads);
        woz_dhgr_caps_synthetic(&caps);
        CK(!woz_dhgr_caps_ok(&caps), "synthetic must not unlock hardware");
        mock_reset(&mock);
        CK(woz_dhgr_enter_bus(&st, &caps, &bus) == -WOZ_DHGR_EOPNOTSUPP, "synthetic hw rc");
        CK(mock.writes == 0 && mock.reads == 0, "synthetic switch access: writes=%d reads=%d",
           mock.writes, mock.reads);
        caps.enhanced_iie = 1; caps.aux0_80col = 1; caps.kernel_dhgr = 1;
        CK(woz_dhgr_caps_ok(&caps), "full caps ok");

        /* Saved RD80STORE/RD80COL=0: exact enter and 8-write leave sequence. */
        mock_reset(&mock);
        mock.store80 = 0x00u; mock.col80 = 0x00u;
        CK(woz_dhgr_enter_bus(&st, &caps, &bus) == 0, "enter rc 00");
        CK(mock.reads == 2 && mock.read_addr[0] == 0xC018u && mock.read_addr[1] == 0xC01Fu,
           "enter reads=%d", mock.reads);
        CK(st.saved80 == 0x00u && st.saved_col80 == 0x00u && st.entered == 1, "saved 00 flags");
        CK(mock.writes == 7, "enter writes=%d", mock.writes);
        for (k = 0; k < 7; ++k) {
            CK(mock.write_addr[k] == enter_addrs[k], "enter addr[%d]=$%04X want $%04X",
               k, mock.write_addr[k], enter_addrs[k]);
            CK(mock.write_val[k] == 0u, "enter val[%d]=$%02X", k, mock.write_val[k]);
        }
        mock_reset(&mock);
        woz_dhgr_leave_bus(&st, &bus);
        CK(mock.writes == 8, "leave writes=%d", mock.writes);
        for (k = 0; k < 8; ++k) {
            CK(mock.write_addr[k] == leave_addrs_00[k], "leave00 addr[%d]=$%04X want $%04X",
               k, mock.write_addr[k], leave_addrs_00[k]);
            CK(mock.write_val[k] == 0u, "leave00 val[%d]=$%02X", k, mock.write_val[k]);
        }
        CK(mock.reads == 0, "leave reads=%d", mock.reads);
        CK(st.entered == 0, "left flag");
        mock_reset(&mock);
        woz_dhgr_leave_bus(&st, &bus);
        CK(mock.writes == 0 && mock.reads == 0, "double leave wrote=%d", mock.writes);

        /* Saved RD80STORE/RD80COL=1: exact enter and restore 80COL/80STORE. */
        mock_reset(&mock);
        mock.store80 = 0x80u; mock.col80 = 0x80u;
        CK(woz_dhgr_enter_bus(&st, &caps, &bus) == 0, "enter rc 80");
        CK(st.saved80 == 0x80u && st.saved_col80 == 0x80u && st.entered == 1, "saved 80 flags");
        CK(mock.writes == 7, "enter80 writes=%d", mock.writes);
        for (k = 0; k < 7; ++k) {
            CK(mock.write_addr[k] == enter_addrs[k], "enter80 addr[%d]=$%04X want $%04X",
               k, mock.write_addr[k], enter_addrs[k]);
            CK(mock.write_val[k] == 0u, "enter80 val[%d]=$%02X", k, mock.write_val[k]);
        }
        mock_reset(&mock);
        woz_dhgr_leave_bus(&st, &bus);
        CK(mock.writes == 8, "leave80 writes=%d", mock.writes);
        for (k = 0; k < 8; ++k) {
            CK(mock.write_addr[k] == leave_addrs_11[k], "leave11 addr[%d]=$%04X want $%04X",
               k, mock.write_addr[k], leave_addrs_11[k]);
            CK(mock.write_val[k] == 0u, "leave11 val[%d]=$%02X", k, mock.write_val[k]);
        }
        CK(mock.reads == 0, "leave80 reads=%d", mock.reads);
        CK(st.entered == 0, "left80 flag");

        /* bus->read == NULL saves nothing; leave restores 40-col/CLR80STORE. */
        mock_reset(&mock);
        CK(woz_dhgr_enter_bus(&st, &caps, &bus_no_read) == 0, "enter rc no-read");
        CK(mock.reads == 0 && mock.writes == 7, "no-read enter reads=%d writes=%d",
           mock.reads, mock.writes);
        CK(st.saved80 == 0u && st.saved_col80 == 0u && st.entered == 1, "no-read saved flags");
        for (k = 0; k < 7; ++k) {
            CK(mock.write_addr[k] == enter_addrs[k], "enterNR addr[%d]=$%04X want $%04X",
               k, mock.write_addr[k], enter_addrs[k]);
            CK(mock.write_val[k] == 0u, "enterNR val[%d]=$%02X", k, mock.write_val[k]);
        }
        mock_reset(&mock);
        woz_dhgr_leave_bus(&st, &bus_no_read);
        CK(mock.reads == 0 && mock.writes == 8, "no-read leave reads=%d writes=%d",
           mock.reads, mock.writes);
        for (k = 0; k < 8; ++k) {
            CK(mock.write_addr[k] == leave_addrs_00[k], "leaveNR addr[%d]=$%04X want $%04X",
               k, mock.write_addr[k], leave_addrs_00[k]);
            CK(mock.write_val[k] == 0u, "leaveNR val[%d]=$%02X", k, mock.write_val[k]);
        }
        CK(st.entered == 0, "leftNR flag");

        setenv(WOZ_DHGR_PROFILE1_ENV, "1", 1);
        rc = woz_dhgr_probe_caps(&caps);
        CK(rc == 0 && woz_dhgr_caps_ok(&caps), "env probe rc=%d", rc);
        unsetenv(WOZ_DHGR_PROFILE1_ENV);
    }
    if (fails) { printf("WOZ_DHGR_HOST FAIL (%d)\n", fails); return 1; }
    printf("WOZ_DHGR_HOST PASS (11x7 mono boundaries, 16x4 color phases, 192-row bars, holes 512+512, 32+32 frames, fail-closed)\n");
    return 0;
}

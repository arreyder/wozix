/* woz_hgr_host_test.c -- GCC ASan/UBSan host unit suite for woz_hgr.h and
 * hgrtest.c presentation/guard contracts (A2-4288, gh#110/gh#118).
 *
 * Includes hgrtest.c with main renamed to exercise the real signal handler
 * and console-restore leave path against a mock $C0xx bus.
 */
#define main hgrtest_cli_main
#include "hgrtest.c"
#undef main

#include <stdio.h>

static int g_fail;
static int g_checks;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

typedef struct {
    int reads;
    int writes;
    uint16_t read_addr[32];
    uint16_t write_addr[256];
    uint8_t write_val[256];
    uint8_t store80; /* RD80STORE ($C018) value: 0x00 or 0x80 */
} mock_bus_t;

static uint8_t mock_read(uint16_t addr, void *ctx)
{
    mock_bus_t *m = (mock_bus_t *)ctx;

    if (m->reads < (int)(sizeof(m->read_addr) / sizeof(m->read_addr[0])))
        m->read_addr[m->reads] = addr;
    m->reads++;
    switch (addr) {
    case 0xC01Au: return 0x80u; /* TEXT  */
    case 0xC01Bu: return 0x00u; /* MIXED */
    case 0xC01Cu: return 0x80u; /* PAGE2 */
    case 0xC01Du: return 0x80u; /* HIRES */
    case 0xC018u: return m->store80; /* 80STORE (default 0x00) */
    default: return 0u;
    }
}

static void mock_write(uint16_t addr, uint8_t value, void *ctx)
{
    mock_bus_t *m = (mock_bus_t *)ctx;

    if (m->writes < (int)(sizeof(m->write_addr) / sizeof(m->write_addr[0]))) {
        m->write_addr[m->writes] = addr;
        m->write_val[m->writes] = value;
    }
    m->writes++;
}

static void mock_reset(mock_bus_t *m)
{
    memset(m, 0, sizeof(*m));
}

static int is_hole_off(int off)
{
    return (off & 0x7F) >= WOZ_HGR_HOLE_BASE;
}

static void test_row_offsets_and_charset(void)
{
    uint8_t seen[WOZ_HGR_BYTES];
    int x, y, i, block, j;
    int visible = 0, holes = 0;

    memset(seen, 0, sizeof(seen));
    for (y = 0; y < (int)WOZ_HGR_ROWS; ++y) {
        int formula = ((y & 7) << 10) | (((y >> 3) & 7) << 7) | ((y >> 6) * 40);
        CHECK((int)woz_hgr_row_off[y] == formula);
        CHECK((int)woz_hgr_row_off[y] + 39 < (int)WOZ_HGR_BYTES);
        for (x = 0; x < (int)WOZ_HGR_ROW_BYTES; ++x) {
            int off = (int)woz_hgr_row_off[y] + x;
            CHECK(!is_hole_off(off));
            if (off >= 0 && off < (int)WOZ_HGR_BYTES) {
                CHECK(seen[off] == 0u);
                seen[off] = 1u;
                visible++;
            }
        }
    }
    for (block = 0; block < (int)WOZ_HGR_HOLE_BLOCKS; ++block) {
        for (j = 0; j < (int)WOZ_HGR_HOLE_BYTES; ++j) {
            int off = woz_hgr_hole_offset(block, j);
            CHECK(off >= 0 && off < (int)WOZ_HGR_BYTES);
            CHECK(is_hole_off(off));
            if (off >= 0 && off < (int)WOZ_HGR_BYTES) {
                CHECK(seen[off] == 0u);
                seen[off] = 1u;
                holes++;
            }
        }
    }
    CHECK(visible == (int)(192 * 40));
    CHECK(holes == 512);
    for (i = 0; i < (int)WOZ_HGR_BYTES; ++i)
        CHECK(seen[i] == 1u);
    CHECK(woz_hgr_row_off[0] == 0x0000u);
    CHECK(woz_hgr_row_off[1] == 0x0400u);
    CHECK(woz_hgr_row_off[8] == 0x0080u);
    CHECK(woz_hgr_row_off[16] == 0x0100u);
    CHECK(woz_hgr_row_off[64] == 0x0028u);
    CHECK(woz_hgr_row_off[191] == 0x1FD0u);

    for (x = 0; x < (int)WOZ_HGR_PIXELS_X; ++x) {
        CHECK((int)woz_hgr_x_byte[x] == x / 7);
        CHECK((int)woz_hgr_x_bit[x] == (1 << (x % 7)));
    }
}

static void test_exact_pixel_bits(void)
{
    static uint8_t pg[WOZ_HGR_BYTES];
    static const int xs[] = { 0, 6, 7, 255, 256, 279 };
    static const int ys[] = { 0, 7, 8, 63, 64, 127, 128, 191 };
    int xi, yi, i;

    for (yi = 0; yi < (int)(sizeof(ys) / sizeof(ys[0])); ++yi) {
        for (xi = 0; xi < (int)(sizeof(xs) / sizeof(xs[0])); ++xi) {
            int x = xs[xi];
            int y = ys[yi];
            int off = (int)woz_hgr_row_off[y] + (x / 7);
            uint8_t mask = (uint8_t)(1u << (x % 7));

            woz_hgr_hole_init(pg, 0u);
            woz_hgr_plot(pg, x, y);
            CHECK(woz_hgr_holes_intact(pg));
            CHECK(pg[off] == mask);
            for (i = 0; i < (int)WOZ_HGR_BYTES; ++i) {
                if (is_hole_off(i))
                    continue;
                if (i == off)
                    CHECK(pg[i] == mask);
                else
                    CHECK(pg[i] == 0u);
            }
            CHECK(woz_hgr_x_byte[x] == (uint8_t)(x / 7));
            CHECK(woz_hgr_x_bit[x] == mask);

            /* bit7 KEEP / SET / CLEAR semantics on the same exact bit. */
            woz_hgr_hole_init(pg, 0u);
            woz_hgr_plot_ex(pg, x, y, 1, WOZ_HGR_BIT7_SET);
            CHECK(pg[off] == (uint8_t)(mask | 0x80u));
            woz_hgr_plot_ex(pg, x, y, 1, WOZ_HGR_BIT7_KEEP);
            CHECK(pg[off] == (uint8_t)(mask | 0x80u));
            woz_hgr_plot_ex(pg, x, y, 0, WOZ_HGR_BIT7_KEEP);
            CHECK(pg[off] == 0x80u);
            woz_hgr_plot_ex(pg, x, y, 1, WOZ_HGR_BIT7_CLEAR);
            CHECK(pg[off] == mask);
            woz_hgr_plot_ex(pg, x, y, 0, WOZ_HGR_BIT7_SET);
            CHECK(pg[off] == 0x80u);
            CHECK(woz_hgr_holes_intact(pg));
        }
    }

    /* Out-of-range writes are ignored and holes untouched. */
    woz_hgr_hole_init(pg, 0u);
    woz_hgr_plot_ex(pg, -1, 0, 1, WOZ_HGR_BIT7_KEEP);
    woz_hgr_plot_ex(pg, 280, 0, 1, WOZ_HGR_BIT7_KEEP);
    woz_hgr_plot_ex(pg, 0, -1, 1, WOZ_HGR_BIT7_KEEP);
    woz_hgr_plot_ex(pg, 0, 192, 1, WOZ_HGR_BIT7_KEEP);
    for (i = 0; i < (int)WOZ_HGR_BYTES; ++i) {
        if (!is_hole_off(i))
            CHECK(pg[i] == 0u);
    }
    CHECK(woz_hgr_holes_intact(pg));
}

static void test_clear_line_and_holes(void)
{
    static uint8_t pg[WOZ_HGR_BYTES];
    int i, visible_set = 0;

    woz_hgr_hole_init(pg, 0x55u);
    CHECK(woz_hgr_holes_intact(pg));
    woz_hgr_clear_page(pg);
    CHECK(woz_hgr_holes_intact(pg));
    for (i = 0; i < (int)WOZ_HGR_BYTES; ++i) {
        if (!is_hole_off(i))
            CHECK(pg[i] == 0u);
    }
    woz_hgr_line(pg, 0, 0, 279, 191);
    CHECK(woz_hgr_holes_intact(pg));
    for (i = 0; i < (int)WOZ_HGR_BYTES; ++i) {
        if (!is_hole_off(i) && pg[i] != 0u)
            visible_set++;
    }
    CHECK(visible_set > 100);
    CHECK((pg[woz_hgr_row_off[0] + 0] & 0x01u) != 0u);
    CHECK((pg[woz_hgr_row_off[191] + 39] & 0x40u) != 0u);
}

static size_t span_append(uint8_t *stream, size_t pos, int row, int boff,
                          const uint8_t *payload, int len)
{
    stream[pos++] = (uint8_t)row;
    stream[pos++] = 0u;
    stream[pos++] = (uint8_t)boff;
    stream[pos++] = (uint8_t)len;
    if (payload && len > 0) {
        memcpy(stream + pos, payload, (size_t)len);
        pos += (size_t)len;
    }
    return pos;
}

static void test_dirty_spans(void)
{
    static uint8_t pg[WOZ_HGR_BYTES];
    static uint8_t pg_copy[WOZ_HGR_BYTES];
    static uint8_t stream[512];
    uint8_t payload[40];
    static const int rows[] = { 0, 7, 8, 63, 64, 127, 128, 191 };
    size_t pos = 0, used = 0;
    int i, n;

    woz_hgr_hole_init(pg, 0xAAu);
    for (i = 0; i < 40; ++i)
        payload[i] = (uint8_t)(0x81u + (unsigned int)i);
    for (i = 0; i < (int)(sizeof(rows) / sizeof(rows[0])); ++i) {
        int len = (i == 0) ? 1 : ((i == 1) ? 40 : (i + 3));
        int boff = (i == 1) ? 0 : ((i == 2) ? 40 - len : (i % 7));
        pos = span_append(stream, pos, rows[i], boff, payload, len);
    }
    n = woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used);
    CHECK(n == (int)(sizeof(rows) / sizeof(rows[0])));
    CHECK(used == pos);
    CHECK(woz_hgr_holes_intact(pg));
    {
        size_t p = 0;
        for (i = 0; i < (int)(sizeof(rows) / sizeof(rows[0])); ++i) {
            int row = stream[p++];
            int hi = stream[p++];
            int boff = stream[p++];
            int len = stream[p++];
            CHECK(hi == 0);
            CHECK(memcmp(pg + woz_hgr_row_off[row] + boff, stream + p, (size_t)len) == 0);
            p += (size_t)len;
        }
        CHECK(p == pos);
    }

    /* bit7 SET/CLEAR on span copy. */
    woz_hgr_hole_init(pg, 0u);
    pos = 0;
    {
        uint8_t v[4] = { 0x01u, 0x7Fu, 0x80u, 0x41u };
        pos = span_append(stream, pos, 8, 5, v, 4);
    }
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_SET, &used) == 1);
    CHECK(used == pos);
    CHECK(pg[woz_hgr_row_off[8] + 5] == 0x81u);
    CHECK(pg[woz_hgr_row_off[8] + 6] == 0xFFu);
    CHECK(pg[woz_hgr_row_off[8] + 7] == 0x80u);
    CHECK(pg[woz_hgr_row_off[8] + 8] == 0xC1u);
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_CLEAR, &used) == 1);
    CHECK(pg[woz_hgr_row_off[8] + 5] == 0x01u);
    CHECK(pg[woz_hgr_row_off[8] + 6] == 0x7Fu);
    CHECK(pg[woz_hgr_row_off[8] + 7] == 0x00u);
    CHECK(pg[woz_hgr_row_off[8] + 8] == 0x41u);

    /* Explicit 4-byte EOF sentinel {FF FF 00 00} ends cleanly; legacy
     * EOF-free stream reaching exact len remains accepted (above). */
    woz_hgr_hole_init(pg, 0u);
    memcpy(pg_copy, pg, sizeof(pg));
    pos = 0;
    {
        uint8_t v[3] = { 0x11u, 0x22u, 0x33u };
        pos = span_append(stream, pos, 191, 37, v, 3);
    }
    stream[pos++] = 0xFFu; stream[pos++] = 0xFFu;
    stream[pos++] = 0x00u; stream[pos++] = 0x00u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == 1);
    CHECK(used == pos);
    CHECK(pg[woz_hgr_row_off[191] + 37] == 0x11u);
    CHECK(pg[woz_hgr_row_off[191] + 38] == 0x22u);
    CHECK(pg[woz_hgr_row_off[191] + 39] == 0x33u);
    CHECK(woz_hgr_holes_intact(pg));
    /* EOF only terminates at a record boundary with len=0; malformed
     * high-row/zero-len forms stay fail-closed -EINVAL with no writes. */
    woz_hgr_hole_init(pg, 0u);
    memcpy(pg_copy, pg, sizeof(pg));
    pos = 0;
    stream[pos++] = 0xFFu; stream[pos++] = 0xFFu; stream[pos++] = 0x00u; stream[pos++] = 0x01u;
    stream[pos++] = 0x55u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    pos = 0;
    stream[pos++] = 0xBFu; stream[pos++] = 0x00u; stream[pos++] = 39u; stream[pos++] = 0u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    pos = 0;
    stream[pos++] = 0xBFu; stream[pos++] = 0x00u; stream[pos++] = 39u; stream[pos++] = 255u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    pos = 0;
    stream[pos++] = 0x00u; stream[pos++] = 0x01u; stream[pos++] = 0u; stream[pos++] = 1u;
    stream[pos++] = 0x55u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    CHECK(memcmp(pg, pg_copy, sizeof(pg)) == 0);
    CHECK(woz_hgr_holes_intact(pg));

    /* malformed headers: -EINVAL */
    woz_hgr_hole_init(pg, 0u);
    memcpy(pg_copy, pg, sizeof(pg));
    pos = 0;
    stream[pos++] = 192u; stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 1u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    CHECK(used == 4u);
    pos = 0;
    stream[pos++] = 0u; stream[pos++] = 1u; stream[pos++] = 0u; stream[pos++] = 1u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    pos = 0;
    stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 40u; stream[pos++] = 1u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    pos = 0;
    stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 0u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    pos = 0;
    stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 30u; stream[pos++] = 11u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    pos = 0;
    stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 255u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    CHECK(woz_hgr_blit_spans_ram(pg, stream, 0u, WOZ_HGR_BIT7_SET, &used) == 0);
    CHECK(used == 0u);
    CHECK(memcmp(pg, pg_copy, sizeof(pg)) == 0);
    CHECK(woz_hgr_holes_intact(pg));

    /* invalid bit7 / null args */
    pos = 0;
    stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 1u; stream[pos++] = 0x5Au;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, 3u, &used) == -WOZ_HGR_EINVAL);
    CHECK(woz_hgr_blit_spans_ram(NULL, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    CHECK(woz_hgr_blit_spans_ram(pg, NULL, 1u, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);

    /* truncated headers / payload: -EIO and no partial row mutation */
    woz_hgr_hole_init(pg, 0u);
    memcpy(pg_copy, pg, sizeof(pg));
    for (i = 1; i <= 3; ++i) {
        uint8_t hdr[4] = { 0u, 0u, 0u, 1u };
        CHECK(woz_hgr_blit_spans_ram(pg, hdr, (size_t)i, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EIO);
    }
    {
        uint8_t trunc[7] = { 8u, 0u, 5u, 4u, 0x11u, 0x22u, 0x33u };
        CHECK(woz_hgr_blit_spans_ram(pg, trunc, sizeof(trunc), WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EIO);
    }
    CHECK(memcmp(pg, pg_copy, sizeof(pg)) == 0);
    CHECK(woz_hgr_holes_intact(pg));

    /* Earlier valid span remains applied when a later span is malformed. */
    woz_hgr_hole_init(pg, 0u);
    pos = 0;
    {
        uint8_t v[2] = { 0x11u, 0x22u };
        pos = span_append(stream, pos, 7, 5, v, 2);
    }
    stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 1u;
    stream[pos++] = 0x33u;
    stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 0u; stream[pos++] = 0u;
    CHECK(woz_hgr_blit_spans_ram(pg, stream, pos, WOZ_HGR_BIT7_KEEP, &used) == -WOZ_HGR_EINVAL);
    CHECK(pg[woz_hgr_row_off[7] + 5] == 0x11u);
    CHECK(pg[woz_hgr_row_off[7] + 6] == 0x22u);
    CHECK(woz_hgr_holes_intact(pg));

    /* Callback stream path and buffer present_spans path. */
    {
        uint8_t p1[WOZ_HGR_BYTES], p2[WOZ_HGR_BYTES];
        woz_hgr_present_ops_t ops;
        woz_hgr_buffer_present_t bctx;
        woz_hgr_ram_src_t src;
        size_t used2 = 0;
        woz_hgr_hole_init(p1, 0u);
        woz_hgr_hole_init(p2, 0u);
        CHECK(woz_hgr_buffer_ops_init(&ops, &bctx, p1, p2) == 0);
        CHECK(woz_hgr_present_page_buf(&ops, 1u) == p1);
        CHECK(woz_hgr_present_page_buf(&ops, 2u) == p2);

        woz_hgr_caps_t syn;
        woz_hgr_caps_synthetic(&syn);
        CHECK(woz_hgr_present_enter(&ops, &syn) == 0);
        pos = 0;
        {
            uint8_t v[3] = { 0x01u, 0x40u, 0x7Fu };
            pos = span_append(stream, pos, 63, 7, v, 3);
        }
        CHECK(woz_hgr_present_spans(&ops, 2u, stream, pos, WOZ_HGR_BIT7_KEEP, &used2) == 1);
        CHECK(used2 == pos);
        CHECK(p2[woz_hgr_row_off[63] + 7] == 0x01u);
        CHECK(p2[woz_hgr_row_off[63] + 8] == 0x40u);
        CHECK(p2[woz_hgr_row_off[63] + 9] == 0x7Fu);
        CHECK(p1[woz_hgr_row_off[63] + 7] == 0u);
        CHECK(woz_hgr_holes_intact(p1));
        CHECK(woz_hgr_holes_intact(p2));

        src.p = stream;
        src.len = pos;
        src.pos = 0u;
        CHECK(woz_hgr_blit_spans(pg, woz_hgr_ram_getc, &src, WOZ_HGR_BIT7_KEEP) == 1);
        CHECK(src.pos == pos);
        CHECK(woz_hgr_present_flip(&ops, 2u) == 0);
        woz_hgr_present_leave(&ops);
        CHECK(woz_hgr_present_flip(&ops, 2u) == -WOZ_HGR_EOPNOTSUPP);
    }
}

static void test_fail_closed_and_canonical_switches(void)
{
    static uint8_t p1[WOZ_HGR_BYTES], p2[WOZ_HGR_BYTES];
    mock_bus_t mock;
    woz_hgr_bus_t bus = { mock_read, mock_write, &mock };
    woz_hgr_present_ops_t ops;
    woz_hgr_switch_present_t sctx;
    woz_hgr_saved_t saved;
    woz_hgr_caps_t c0 = { 0u, 0u };
    woz_hgr_caps_t profile1 = { 1u, 0u };
    woz_hgr_caps_t syn;
    static const uint16_t enter_addrs[5] = { 0xC000u, 0xC054u, 0xC057u, 0xC052u, 0xC050u };
    static const uint16_t read_addrs[5] = { 0xC01Au, 0xC01Bu, 0xC01Cu, 0xC01Du, 0xC018u };
    static const uint16_t leave_addrs[3] = { 0xC054u, 0xC056u, 0xC051u };
    int i;

    memset(p1, 0, sizeof(p1));
    memset(p2, 0, sizeof(p2));
    woz_hgr_caps_synthetic(&syn);
    CHECK(!woz_hgr_caps_ok(NULL));
    CHECK(!woz_hgr_caps_ok(&c0));
    CHECK(woz_hgr_caps_ok(&profile1));
    CHECK(woz_hgr_caps_ok(&syn));
    CHECK(woz_hgr_marker_profile1("quiet hgr_profile=1 console") == 1);
    CHECK(woz_hgr_marker_profile1("xhgr_profile=1") == 0);
    CHECK(woz_hgr_marker_profile1("hgr_profile=0") == 0);

    /* Direct canonical switch helper: EOPNOTSUPP with ZERO bus accesses. */
    mock_reset(&mock);
    CHECK(woz_hgr_enter_bus(&saved, &c0, &bus) == -WOZ_HGR_EOPNOTSUPP);
    CHECK(mock.reads == 0 && mock.writes == 0);

    /* Present ops wrapper: fail-closed before invoking enter at all. */
    CHECK(woz_hgr_switch_ops_init(&ops, &sctx, &bus, p1, p2) == 0);
    mock_reset(&mock);
    CHECK(woz_hgr_present_enter(&ops, &c0) == -WOZ_HGR_EOPNOTSUPP);
    CHECK(mock.reads == 0 && mock.writes == 0);
    CHECK(sctx.entered == 0u);
    CHECK(woz_hgr_present_flip(&ops, 1u) == -WOZ_HGR_EOPNOTSUPP);
    CHECK(mock.writes == 0);
    woz_hgr_present_leave(&ops);
    CHECK(mock.writes == 0);

    /* Buffer ops also fail closed on absent caps. */
    {
        woz_hgr_present_ops_t bops;
        woz_hgr_buffer_present_t bctx;
        CHECK(woz_hgr_buffer_ops_init(&bops, &bctx, p1, p2) == 0);
        CHECK(woz_hgr_present_enter(&bops, &c0) == -WOZ_HGR_EOPNOTSUPP);
        CHECK(bctx.entered == 0u);
        CHECK(woz_hgr_present_flip(&bops, 1u) == -WOZ_HGR_EOPNOTSUPP);
        CHECK(woz_hgr_present_spans(&bops, 1u, NULL, 0u, WOZ_HGR_BIT7_KEEP, NULL) == 0);
    }

    /* Canonical enter -> flip -> leave sequence on mock bus. */
    mock_reset(&mock);
    CHECK(woz_hgr_present_enter(&ops, &profile1) == 0);
    CHECK(mock.reads == 5);
    for (i = 0; i < 5; ++i)
        CHECK(mock.read_addr[i] == read_addrs[i]);
    CHECK(mock.writes == 5);
    for (i = 0; i < 5; ++i) {
        CHECK(mock.write_addr[i] == enter_addrs[i]);
        CHECK(mock.write_val[i] == 0u);
    }
    CHECK(sctx.entered == 1u);
    CHECK(sctx.page == 1u);
    CHECK(sctx.saved.entered == 1u);
    CHECK(sctx.saved.page == 1u);
    CHECK(sctx.saved.profile1 == 1u && sctx.saved.synthetic == 0u);
    CHECK(sctx.saved.text == 0x80u);
    CHECK(sctx.saved.mixed == 0x00u);
    CHECK(sctx.saved.page2 == 0x80u);
    CHECK(sctx.saved.hires == 0x80u);
    CHECK(sctx.saved.store80 == 0x00u);
    CHECK(woz_hgr_present_page_buf(&ops, 1u) == p1);
    CHECK(woz_hgr_present_page_buf(&ops, 2u) == p2);
    CHECK(woz_hgr_present_page_buf(&ops, 3u) == NULL);
    CHECK(woz_hgr_present_spans(&ops, 1u, NULL, 0u, WOZ_HGR_BIT7_KEEP, NULL) == -WOZ_HGR_EOPNOTSUPP);

    mock_reset(&mock);
    CHECK(woz_hgr_present_flip(&ops, 2u) == 0);
    CHECK(mock.writes == 1 && mock.write_addr[0] == 0xC055u && mock.write_val[0] == 0u);
    CHECK(mock.reads == 0);
    CHECK(sctx.page == 2u && sctx.saved.page == 2u);
    mock_reset(&mock);
    CHECK(woz_hgr_present_flip(&ops, 1u) == 0);
    CHECK(mock.writes == 1 && mock.write_addr[0] == 0xC054u);
    CHECK(woz_hgr_present_flip(&ops, 3u) == -WOZ_HGR_EINVAL);
    CHECK(mock.writes == 1);

    mock_reset(&mock);
    woz_hgr_present_leave(&ops);
    CHECK(mock.writes == 3);
    for (i = 0; i < 3; ++i) {
        CHECK(mock.write_addr[i] == leave_addrs[i]);
        CHECK(mock.write_val[i] == 0u);
    }
    CHECK(mock.reads == 0);
    CHECK(sctx.entered == 0u && sctx.saved.entered == 0u);
    mock_reset(&mock);
    woz_hgr_present_leave(&ops);
    CHECK(mock.writes == 0);
    CHECK(woz_hgr_present_flip(&ops, 1u) == -WOZ_HGR_EOPNOTSUPP);
    CHECK(mock.writes == 0);
}

static void test_80store_restore(void)
{
    static uint8_t p1[WOZ_HGR_BYTES], p2[WOZ_HGR_BYTES];
    mock_bus_t mock;
    woz_hgr_bus_t bus = { mock_read, mock_write, &mock };
    woz_hgr_present_ops_t ops;
    woz_hgr_switch_present_t sctx;
    woz_hgr_caps_t profile1 = { 1u, 0u };
    static const uint16_t leave4_addrs[4] = {
        0xC054u, 0xC056u, 0xC051u, 0xC001u
    };
    int i;

    memset(p1, 0, sizeof(p1));
    memset(p2, 0, sizeof(p2));
    CHECK(woz_hgr_switch_ops_init(&ops, &sctx, &bus, p1, p2) == 0);

    /* Saved RD80STORE=1: enter clears 80STORE, leave restores SET80STORE
     * ($C001) only after PAGE1 -> LORES -> TXTON. */
    mock_reset(&mock);
    mock.store80 = 0x80u;
    CHECK(woz_hgr_present_enter(&ops, &profile1) == 0);
    CHECK(sctx.saved.store80 == 0x80u);
    CHECK(mock.writes == 5);
    CHECK(mock.write_addr[0] == 0xC000u);
    mock_reset(&mock);
    woz_hgr_present_leave(&ops);
    CHECK(mock.writes == 4);
    for (i = 0; i < 4; ++i) {
        CHECK(mock.write_addr[i] == leave4_addrs[i]);
        CHECK(mock.write_val[i] == 0u);
    }
    CHECK(mock.reads == 0);
    CHECK(sctx.entered == 0u && sctx.saved.entered == 0u);

    /* Saved RD80STORE=0 keeps the exact 3-write leave sequence. */
    mock_reset(&mock);
    CHECK(woz_hgr_present_enter(&ops, &profile1) == 0);
    CHECK(sctx.saved.store80 == 0x00u);
    mock_reset(&mock);
    woz_hgr_present_leave(&ops);
    CHECK(mock.writes == 3);
    for (i = 0; i < 3; ++i) {
        CHECK(mock.write_addr[i] == leave4_addrs[i]);
        CHECK(mock.write_val[i] == 0u);
    }
    CHECK(mock.reads == 0);
    CHECK(sctx.entered == 0u && sctx.saved.entered == 0u);
}

static void test_sigint_console_restore(void)
{
    static uint8_t p1[WOZ_HGR_BYTES], p2[WOZ_HGR_BYTES];
    static mock_bus_t mock;
    woz_hgr_bus_t bus = { mock_read, mock_write, &mock };
    woz_hgr_present_ops_t ops;
    woz_hgr_switch_present_t sctx;
    woz_hgr_caps_t profile1 = { 1u, 0u };
    int enter_writes;

    mock_reset(&mock);
    memset(p1, 0, sizeof(p1));
    memset(p2, 0, sizeof(p2));
    CHECK(woz_hgr_switch_ops_init(&ops, &sctx, &bus, p1, p2) == 0);
    g_hgr_stop_flag = 0;
    CHECK(hgrtest_install_signals() == 0);
    CHECK(hgrtest_enter_display(&profile1, &ops) == 0);
    enter_writes = mock.writes;
    CHECK(enter_writes == 5);
    CHECK(mock.write_addr[0] == 0xC000u);
    CHECK(mock.write_addr[4] == 0xC050u);
    CHECK(woz_hgr_holes_intact(p1));
    CHECK(woz_hgr_holes_intact(p2));

    /* Simulated SIGINT sets stop flag; leave restores PAGE1/LORES/TXTON. */
    CHECK(raise(SIGINT) == 0);
    hgrtest_service_signals();
    CHECK(hgrtest_stop_requested() == 1);
    hgrtest_leave_display();
    CHECK(mock.writes == enter_writes + 3);
    CHECK(mock.write_addr[enter_writes + 0] == 0xC054u);
    CHECK(mock.write_addr[enter_writes + 1] == 0xC056u);
    CHECK(mock.write_addr[enter_writes + 2] == 0xC051u);
    CHECK(mock.write_val[enter_writes + 0] == 0u);
    CHECK(mock.write_val[enter_writes + 1] == 0u);
    CHECK(mock.write_val[enter_writes + 2] == 0u);
    CHECK(sctx.entered == 0u && sctx.saved.entered == 0u);
    hgrtest_restore_signals();
    CHECK(g_hgr_signals_installed == 0u);
    hgrtest_leave_display();
    CHECK(mock.writes == enter_writes + 3);
    g_hgr_ops_ptr = NULL;
}

int main(void)
{
    test_row_offsets_and_charset();
    test_exact_pixel_bits();
    test_clear_line_and_holes();
    test_dirty_spans();
    test_fail_closed_and_canonical_switches();
    test_80store_restore();
    test_sigint_console_restore();
    if (g_fail == 0) {
        printf("WOZ_HGR_HOST PASS (%d checks)\n", g_checks);
        return 0;
    }
    fprintf(stderr, "WOZ_HGR_HOST FAIL (%d failures, %d checks)\n", g_fail, g_checks);
    return 1;
}

/* hgrtest.c -- Native 280x192 dual-page Apple //e HGR verification tool
 * and CPU-reference WozGL wireframe backend (A2-4285, gh#110/gh#118/gh#70).
 *
 * Modes:
 *   --mode pattern   deterministic 280x192 HGR verification pattern
 *   --mode torus     CPU-only WozGL torus32 wireframe on Page 1/Page 2
 *   --mode cube      CPU-only WozGL cube wireframe on Page 1/Page 2
 *
 * Every frame clears the back page, draws, and flips with ONE strobe
 * ($C054 Page 1 / $C055 Page 2; 80STORE is clear).  This tool never touches
 * apps/maux/wozcube.c, wozcube_fpga.h, firmware/wpu-gfx, or any kernel
 * source; WozGL geometry stays on the CPU (WZ_GEOM_CPU, no WPU transport).
 *
 * A2-4312 CPU-only fast path (torus/cube WozGL frames): each page keeps its
 * own 4-byte woz_hgr_bbox_t; frame N clears only the N-2 dirty box on that
 * page (cold pages use woz_hgr_clear_visible_fast) and edges draw through
 * the incremental woz_hgr_line_fast() with bit-identical pixels.  The
 * per-frame visible checksum is computed only when --verify is requested
 * (without --verify the frame/DONE sum is 0 and --verify output/checksums
 * are unchanged).
 *
 * Safety: without --buffer the HGR capability probe must succeed (kernel
 * marker hgr_profile=1 on 65C02, or explicit offline WOZ_HGR_PROFILE1=1
 * on HOST).  Otherwise exit 3 with EOPNOTSUPP before any page/softswitch
 * access.  --buffer is the explicit synthetic/offline test mode for
 * host/emulator runs (cmdsim/a2emu65); a local console is also required on
 * 65C02 hardware mode.  Normal/error/SIGINT/SIGTERM/SIGHUP exits restore
 * the console with PAGE1 -> LORES -> TXTON.
 *
 * Usage:
 *   hgrtest [--mode pattern|torus|cube] [--frames N] [--page 1|2]
 *           [--verify] [--buffer] [--dump PATH]
 * Exit: 0 ok, 2 bad args, 3 guard/init/local-console, 4 dump I/O error.
 */
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#if defined(__mos__)
#include <maux.h>
#endif

#include "cli_help.h"
#include "woz_hgr.h"
#include "woz_hgr_fast.h"
#include "wozgl.h"

enum {
    HGRTEST_MODE_PATTERN = 0,
    HGRTEST_MODE_TORUS = 1,
    HGRTEST_MODE_CUBE = 2
};

typedef struct {
    uint8_t mode;
    uint16_t frames;
    uint8_t start_page;
    uint8_t verify;
    uint8_t buffer;
    const char *dump_path;
} hgrtest_opts_t;

/* Guest argv is high-bit staged by cmdsim/kernel; compare with bit7 masked. */
static int hgrtest_streq(const char *a, const char *b)
{
    while (*b) {
        if (((unsigned char)*a & 0x7Fu) != (unsigned char)*b)
            return 0;
        a++;
        b++;
    }
    return ((unsigned char)*a & 0x7Fu) == 0u;
}

/* Caller-owned userland page buffers (normal BSS/heap, NEVER hardcoded
 * $2000/$4000).  Presentation into Main RAM/switch state is decoupled via
 * woz_hgr_present_ops_t. */
static uint8_t g_hgrtest_pages[2][WOZ_HGR_BYTES];
static woz_hgr_present_ops_t g_hgr_ops;
static woz_hgr_buffer_present_t g_hgr_buffer_ctx;
static woz_hgr_switch_present_t g_hgr_switch_ctx;
static const woz_hgr_present_ops_t *g_hgr_ops_ptr;
static woz_hgr_caps_t g_hgr_caps;
static uint8_t g_hgr_active;
static uint8_t g_hgr_current_page;
static uint8_t *g_hgr_target_page;
static uint8_t g_hgr_target_num;
static woz_hgr_bbox_t g_hgr_bbox[2];
static uint8_t g_hgr_bbox_valid[2];
static wz_mesh_t g_hgr_mesh_handle;
static uint8_t g_hgr_wz_open;

static volatile sig_atomic_t g_hgr_stop_flag;
static uint8_t g_hgr_signals_installed;
typedef void (*hgrtest_sighandler_t)(int);
static hgrtest_sighandler_t g_hgr_old_int;
static hgrtest_sighandler_t g_hgr_old_term;
static hgrtest_sighandler_t g_hgr_old_hup;

#if !defined(__mos__)
static uint8_t hgrtest_host_bus_read(uint16_t addr, void *ctx)
{
    (void)addr;
    (void)ctx;
    return 0u;
}

static void hgrtest_host_bus_write(uint16_t addr, uint8_t value, void *ctx)
{
    (void)addr;
    (void)value;
    (void)ctx;
}

static const woz_hgr_bus_t hgrtest_host_bus = {
    hgrtest_host_bus_read, hgrtest_host_bus_write, NULL
};
#endif

/* ---- tiny raw output helpers (no stdio / no 32-bit division) ---- */

static char *hgr_put_s(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static char *hgr_put_u16(char *p, unsigned int v)
{
    char tmp[6];
    int n = 0;

    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v != 0u) {
            tmp[n++] = (char)('0' + (char)(v % 10u));
            v /= 10u;
        }
    }
    while (n > 0)
        *p++ = tmp[--n];
    return p;
}

static char *hgr_put_hex8(char *p, uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    int shift;

    for (shift = 28; shift >= 0; shift -= 4)
        *p++ = hx[(v >> (unsigned int)shift) & 15u];
    return p;
}

static void hgrtest_write_str(int fd, const char *s)
{
    (void)write(fd, s, strlen(s));
}

/* ---- signals ---- */

static void hgrtest_on_signal(int sig)
{
    (void)sig;
    g_hgr_stop_flag = 1;
}

static int hgrtest_install_signals(void)
{
    g_hgr_signals_installed = 0u;
    g_hgr_old_int = signal(SIGINT, hgrtest_on_signal);
    g_hgr_old_term = signal(SIGTERM, hgrtest_on_signal);
    g_hgr_old_hup = signal(SIGHUP, hgrtest_on_signal);
    if (g_hgr_old_int == SIG_ERR || g_hgr_old_term == SIG_ERR ||
        g_hgr_old_hup == SIG_ERR)
        return -1;
    g_hgr_signals_installed = 1u;
    return 0;
}

static void hgrtest_restore_signals(void)
{
    if (!g_hgr_signals_installed)
        return;
    (void)signal(SIGINT, g_hgr_old_int);
    (void)signal(SIGTERM, g_hgr_old_term);
    (void)signal(SIGHUP, g_hgr_old_hup);
    g_hgr_signals_installed = 0u;
}

static int hgrtest_stop_requested(void)
{
    return g_hgr_stop_flag != 0;
}

static void hgrtest_service_signals(void)
{
#if defined(__mos__)
    (void)maux_sigdispatch();
#endif
}

/* ---- display guard / switch wrappers ---- */

/* Enter HGR only when caps permit; on failure no ops enter callback, no
 * page init, and no output state is mutated.  Drawing always targets the
 * caller-owned page buffers returned by the present ops. */
static int hgrtest_enter_display(const woz_hgr_caps_t *caps,
                                 const woz_hgr_present_ops_t *ops)
{
    int rc;
    uint8_t *p1;
    uint8_t *p2;

    if (!caps || !ops)
        return -WOZ_HGR_EINVAL;
    g_hgr_caps = *caps;
    g_hgr_ops_ptr = ops;
    rc = woz_hgr_present_enter(ops, caps);
    if (rc != 0) {
        g_hgr_active = 0u;
        return rc;
    }
    p1 = woz_hgr_present_page_buf(ops, 1u);
    p2 = woz_hgr_present_page_buf(ops, 2u);
    if (!p1 || !p2) {
        woz_hgr_present_leave(ops);
        g_hgr_active = 0u;
        return -WOZ_HGR_EINVAL;
    }
    woz_hgr_bbox_reset(&g_hgr_bbox[0]);
    woz_hgr_bbox_reset(&g_hgr_bbox[1]);
    g_hgr_bbox_valid[0] = 0u;
    g_hgr_bbox_valid[1] = 0u;
#if !defined(__mos__)
    woz_hgr_hole_init(p1, 0u);
    woz_hgr_hole_init(p2, 0u);
#endif
    g_hgr_active = 1u;
    g_hgr_current_page = 1u;
    g_hgr_target_num = 1u;
    g_hgr_target_page = p1;
    return 0;
}

static void hgrtest_leave_display(void)
{
    if (!g_hgr_active || !g_hgr_ops_ptr)
        return;
    woz_hgr_present_leave(g_hgr_ops_ptr);
    g_hgr_active = 0u;
}

/* ---- deterministic 280x192 HGR test pattern ---- */

static void hgrtest_fill_rect(uint8_t *page, int x0, int y0, int x1, int y1)
{
    int x, y;

    for (y = y0; y <= y1; ++y)
        for (x = x0; x <= x1; ++x)
            woz_hgr_plot_ex(page, x, y, 1, WOZ_HGR_BIT7_KEEP);
}

static void hgrtest_clear_rect(uint8_t *page, int x0, int y0, int x1, int y1)
{
    int x, y;

    for (y = y0; y <= y1; ++y)
        for (x = x0; x <= x1; ++x)
            woz_hgr_plot_ex(page, x, y, 0, WOZ_HGR_BIT7_CLEAR);
}

static void hgrtest_pattern_draw(uint8_t *page, uint8_t page_num)
{
    int cx, cy;

    if (!page)
        return;

    /* 1-pixel outer border at x=0, x=279, y=0, y=191. */
    woz_hgr_line(page, 0, 0, 279, 0);
    woz_hgr_line(page, 0, 191, 279, 191);
    woz_hgr_line(page, 0, 0, 0, 191);
    woz_hgr_line(page, 279, 0, 279, 191);

    /* 8-row interleave band checker: 24x8 cells of 8x8 pixels,
     * x=16..207, y=16..79.  Each 8-pixel row group (cy) shifts phase. */
    for (cy = 0; cy < 8; ++cy) {
        for (cx = 0; cx < 24; ++cx) {
            if (((cx + cy) & 1) == 0) {
                int x0 = 16 + cx * 8;
                int y0 = 16 + cy * 8;
                hgrtest_fill_rect(page, x0, y0, x0 + 7, y0 + 7);
            }
        }
    }

    /* Diagonal X across the full 280x192 surface. */
    woz_hgr_line(page, 0, 0, 279, 191);
    woz_hgr_line(page, 279, 0, 0, 191);

    /* Explicit markers at x=255 (byte 36 bit 3), x=256 (byte 36 bit 4),
     * and x=279 (byte 39 bit 6). */
    woz_hgr_line(page, 255, 64, 255, 128);
    woz_hgr_line(page, 256, 64, 256, 128);
    woz_hgr_line(page, 248, 96, 263, 96);
    woz_hgr_line(page, 252, 72, 258, 72);
    woz_hgr_line(page, 252, 120, 258, 120);

    woz_hgr_line(page, 271, 64, 279, 64);
    woz_hgr_line(page, 271, 96, 279, 96);
    woz_hgr_line(page, 271, 128, 279, 128);
    woz_hgr_line(page, 279, 88, 279, 104);

    /* Page-1 vs Page-2 alternating indicator box: x=228..267, y=16..55.
     * Interior is cleared first so the diagonal cannot pollute the box;
     * page 1 fills the left half, page 2 fills the right half. */
    hgrtest_clear_rect(page, 228, 16, 267, 55);
    woz_hgr_line(page, 228, 16, 267, 16);
    woz_hgr_line(page, 228, 55, 267, 55);
    woz_hgr_line(page, 228, 16, 228, 55);
    woz_hgr_line(page, 267, 16, 267, 55);
    if (page_num == 2u)
        hgrtest_fill_rect(page, 248, 17, 266, 54);
    else
        hgrtest_fill_rect(page, 229, 17, 247, 54);
}

/* ---- WozGL CPU-reference HGR backend (raster=hgr, present dual page) ---- */

static int hgrtest_hgr_init(void)
{
    return 0;
}

static uint8_t hgrtest_target_idx(void)
{
    return (uint8_t)(g_hgr_target_num - 1u);
}

static void hgrtest_hgr_begin(void)
{
    uint8_t idx;

    if (!g_hgr_target_page)
        return;
    idx = hgrtest_target_idx();
    if (g_hgr_bbox_valid[idx]) {
        woz_hgr_clear_bbox(g_hgr_target_page, &g_hgr_bbox[idx]);
    } else {
        woz_hgr_clear_visible_fast(g_hgr_target_page);
        g_hgr_bbox_valid[idx] = 1u;
    }
    woz_hgr_bbox_reset(&g_hgr_bbox[idx]);
}

static void hgrtest_hgr_draw_edge(int16_t x0, int16_t y0, int16_t x1,
                                  int16_t y1, uint8_t depth)
{
    (void)depth;
    if (g_hgr_target_page)
        woz_hgr_line_fast(g_hgr_target_page, (int)x0, (int)y0, (int)x1,
                          (int)y1, &g_hgr_bbox[hgrtest_target_idx()]);
}

static void hgrtest_hgr_draw_vertex(int16_t x, int16_t y, uint8_t depth)
{
    (void)depth;
    if (g_hgr_target_page) {
        woz_hgr_plot(g_hgr_target_page, (int)x, (int)y);
        woz_hgr_bbox_add_point(&g_hgr_bbox[hgrtest_target_idx()], (int)x,
                               (int)y);
    }
}

static void hgrtest_hgr_set_hud(const char *text)
{
    (void)text;
}

static int hgrtest_hgr_end(void)
{
    return 0;
}

static void hgrtest_hgr_shutdown(void)
{
}

static const woz_backend_t hgrtest_hgr_backend = {
    "hgr", WOZ_HGR_PIXELS_X, WOZ_HGR_ROWS, 1, 1,
    hgrtest_hgr_init, hgrtest_hgr_begin, hgrtest_hgr_draw_edge,
    hgrtest_hgr_draw_vertex, hgrtest_hgr_set_hud, hgrtest_hgr_end,
    hgrtest_hgr_shutdown
};

static int hgrtest_wzgl_open(uint8_t mode)
{
    uint8_t mi;

    if (mode == HGRTEST_MODE_TORUS)
        mi = 2u; /* torus32 */
    else if (mode == HGRTEST_MODE_CUBE)
        mi = 0u; /* cube */
    else
        return 0;
    if (wzInit(&hgrtest_hgr_backend, NULL, "hgr-dual-page") != WZ_OK)
        return -1;
    if (wzSetGeometry(WZ_GEOM_CPU) != WZ_OK) {
        wzShutdown();
        return -1;
    }
    g_hgr_mesh_handle = wzUploadMesh(wpu_geom_meshes[mi].nv,
                                     wpu_geom_meshes[mi].v,
                                     wpu_geom_meshes[mi].ne,
                                     wpu_geom_meshes[mi].e);
    if (!g_hgr_mesh_handle) {
        wzShutdown();
        return -1;
    }
    g_hgr_wz_open = 1u;
    return 0;
}

static void hgrtest_wzgl_close(void)
{
    if (g_hgr_wz_open) {
        if (g_hgr_mesh_handle)
            (void)wzFreeMesh(g_hgr_mesh_handle);
        g_hgr_mesh_handle = 0;
        wzShutdown();
        g_hgr_wz_open = 0u;
    }
}

static void hgrtest_wzgl_pose(uint8_t ax, uint8_t ay, uint8_t az)
{
    wzLoadIdentity();
    (void)wzRotatex(ax, 1, 0, 0);
    (void)wzRotatex(ay, 0, 1, 0);
    (void)wzRotatex(az, 0, 0, 1);
    wzColor3ub(255, 255, 255);
}

static int hgrtest_wzgl_draw(void)
{
    int rc;

    wzClear(); /* backend begin_frame clears g_hgr_target_page */
    rc = wzDrawMesh(g_hgr_mesh_handle, WZ_LINES);
    if (rc != WZ_OK)
        return rc;
    wzSwapBuffers();
    return WZ_OK;
}

/* Deterministic 32-bit checksum over the 7680 visible bytes in row-interleave
 * order.  Rotate/add only (no multiply/divide helpers in the pixel path). */
static uint32_t hgrtest_checksum_visible(const uint8_t *page)
{
    uint32_t h = 0x811C9DC5u;
    int y, x;

    if (!page)
        return 0u;
    for (y = 0; y < (int)WOZ_HGR_ROWS; ++y) {
        const uint8_t *row = page + woz_hgr_row_off[y];
        for (x = 0; x < (int)WOZ_HGR_ROW_BYTES; ++x) {
            h ^= (uint32_t)row[x];
            h = (h << 7) | (h >> 25);
            h += 0x9E3779B9u;
        }
    }
    return h;
}

/* Render one frame into its target page, flip with one strobe, return FNV. */
static int hgrtest_render_frame(const hgrtest_opts_t *o, uint16_t frame,
                                const woz_state_t *st, uint32_t *sum_out)
{
    uint8_t target;
    uint8_t *page;
    int rc;

    if (!o || !st)
        return -WOZ_HGR_EINVAL;
    target = (uint8_t)((((unsigned int)(o->start_page - 1u) + (unsigned int)frame) & 1u) + 1u);
    page = woz_hgr_present_page_buf(g_hgr_ops_ptr, target);
    if (!page)
        return -WOZ_HGR_EINVAL;
    g_hgr_target_page = page;
    g_hgr_target_num = target;
    if (o->mode == HGRTEST_MODE_PATTERN) {
        woz_hgr_clear_page(page);
        hgrtest_pattern_draw(page, target);
        g_hgr_bbox_valid[target - 1u] = 0u;
        woz_hgr_bbox_reset(&g_hgr_bbox[target - 1u]);
    } else {
        hgrtest_wzgl_pose(st->ax, st->ay, st->az);
        rc = hgrtest_wzgl_draw();
        if (rc != WZ_OK)
            return rc;
    }
    rc = woz_hgr_present_flip(g_hgr_ops_ptr, target);
    if (rc != 0)
        return rc;
    g_hgr_current_page = target;
    if (sum_out)
        *sum_out = o->verify ? hgrtest_checksum_visible(page) : 0u;
    return 0;
}

static int hgrtest_dump_page(uint8_t page, const char *path)
{
    uint8_t *p;
    int fd;
    size_t off = 0u;

    if (!path)
        return -1;
    p = woz_hgr_present_page_buf(g_hgr_ops_ptr, page);
    if (!p)
        return -1;
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    while (off < (size_t)WOZ_HGR_BYTES) {
        ssize_t n = write(fd, p + off, (size_t)WOZ_HGR_BYTES - off);
        if (n <= 0) {
            (void)close(fd);
            return -1;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0)
        return -1;
    return 0;
}

static int hgrtest_parse_args(int argc, char **argv, hgrtest_opts_t *o)
{
    int i;

    if (!o)
        return 2;
    o->mode = HGRTEST_MODE_PATTERN;
    o->frames = 1u;
    o->start_page = 1u;
    o->verify = 0u;
    o->buffer = 0u;
    o->dump_path = NULL;
    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (hgrtest_streq(a, "-h") || hgrtest_streq(a, "--help"))
            return 1;
        if (hgrtest_streq(a, "--mode")) {
            const char *v;
            if (i + 1 >= argc)
                return 2;
            v = argv[++i];
            if (hgrtest_streq(v, "pattern"))
                o->mode = HGRTEST_MODE_PATTERN;
            else if (hgrtest_streq(v, "torus"))
                o->mode = HGRTEST_MODE_TORUS;
            else if (hgrtest_streq(v, "cube"))
                o->mode = HGRTEST_MODE_CUBE;
            else
                return 2;
        } else if (hgrtest_streq(a, "--frames")) {
            const char *v;
            unsigned int n = 0u;
            if (i + 1 >= argc)
                return 2;
            v = argv[++i];
            if (!*v)
                return 2;
            while (*v) {
                unsigned char c = (unsigned char)*v;
                if (c < '0' || c > '9')
                    return 2;
                n = n * 10u + (unsigned int)(c - '0');
                if (n > 10000u)
                    return 2;
                ++v;
            }
            if (n == 0u)
                return 2;
            o->frames = (uint16_t)n;
        } else if (hgrtest_streq(a, "--page")) {
            const char *v;
            if (i + 1 >= argc)
                return 2;
            v = argv[++i];
            if (hgrtest_streq(v, "1"))
                o->start_page = 1u;
            else if (hgrtest_streq(v, "2"))
                o->start_page = 2u;
            else
                return 2;
        } else if (hgrtest_streq(a, "--verify")) {
            o->verify = 1u;
        } else if (hgrtest_streq(a, "--buffer")) {
            o->buffer = 1u;
        } else if (hgrtest_streq(a, "--dump")) {
            if (i + 1 >= argc)
                return 2;
            o->dump_path = argv[++i];
            if (!o->dump_path[0])
                return 2;
        } else {
            return 2;
        }
    }
    return 0;
}

static void hgrtest_usage(int fd)
{
    static const char usage_text[] =
        "usage: hgrtest [--mode pattern|torus|cube] [--frames N] [--page 1|2]\n"
        "               [--verify] [--buffer] [--dump PATH]\n"
        "  pattern  280x192 HGR verification pattern (default)\n"
        "  torus    CPU-reference WozGL torus32 wireframe on dual-page HGR\n"
        "  cube     CPU-reference WozGL cube wireframe on dual-page HGR\n"
        "  --buffer explicit host/emulator synthetic mode (offline tests only)\n"
        "  without --buffer requires kernel marker hgr_profile=1 (fail-closed EOPNOTSUPP)\n";
    hgrtest_write_str(fd, usage_text);
}

static void hgrtest_emit_frame(uint16_t frame, uint8_t page, uint32_t sum)
{
    char line[96];
    char *p = line;

    p = hgr_put_s(p, "HGRTEST_FRAME frame=");
    p = hgr_put_u16(p, (unsigned int)frame);
    p = hgr_put_s(p, " page=");
    p = hgr_put_u16(p, (unsigned int)page);
    p = hgr_put_s(p, " sum=");
    p = hgr_put_hex8(p, sum);
    *p++ = '\n';
    *p = '\0';
    hgrtest_write_str(1, line);
}

static void hgrtest_emit_stats(const hgrtest_opts_t *o, uint16_t draws)
{
    char line[192];
    char *p = line;

    p = hgr_put_s(p, "HGRTEST_STATS mode=");
    if (o->mode == HGRTEST_MODE_TORUS)
        p = hgr_put_s(p, "torus mesh=torus32");
    else if (o->mode == HGRTEST_MODE_CUBE)
        p = hgr_put_s(p, "cube mesh=cube");
    else
        p = hgr_put_s(p, "pattern");
    if (o->mode == HGRTEST_MODE_PATTERN) {
        p = hgr_put_s(p, " engine=none raster=hgr present=hgr-dual-page");
    } else {
        p = hgr_put_s(p, " geom=cpu raster=hgr present=hgr-dual-page");
        p = hgr_put_s(p, " wpu=WPU_ABSENT draws=");
        p = hgr_put_u16(p, (unsigned int)draws);
        p = hgr_put_s(p, " wpu_calls=0 bytes_in=0 bytes_out=0");
    }
    *p++ = '\n';
    *p = '\0';
    hgrtest_write_str(1, line);
}

static void hgrtest_emit_done(const hgrtest_opts_t *o, uint16_t done,
                              uint8_t page, uint32_t sum)
{
    char line[128];
    char *p = line;

    p = hgr_put_s(p, "HGRTEST_DONE mode=");
    if (o->mode == HGRTEST_MODE_TORUS)
        p = hgr_put_s(p, "torus");
    else if (o->mode == HGRTEST_MODE_CUBE)
        p = hgr_put_s(p, "cube");
    else
        p = hgr_put_s(p, "pattern");
    p = hgr_put_s(p, " frames=");
    p = hgr_put_u16(p, (unsigned int)done);
    p = hgr_put_s(p, " page=");
    p = hgr_put_u16(p, (unsigned int)page);
    p = hgr_put_s(p, " sum=");
    p = hgr_put_hex8(p, sum);
    *p++ = '\n';
    *p = '\0';
    hgrtest_write_str(1, line);
}

static int hgrtest_exec(const hgrtest_opts_t *o)
{
    woz_hgr_caps_t caps;
    woz_state_t st;
    uint16_t done = 0u;
    uint8_t last_page = 1u;
    uint32_t last_sum = 0u;
    int rc, dump_fail = 0;

    if (!o)
        return 2;
    if (o->buffer) {
        woz_hgr_caps_synthetic(&caps);
        rc = 0;
    } else {
        rc = woz_hgr_probe_caps(&caps);
        if (rc != 0) {
            hgrtest_write_str(2, "hgrtest: EOPNOTSUPP: HGR capability unavailable "
                                 "(Profile-0 flat kernel or missing hgr_profile=1 marker); "
                                 "use --buffer only for offline tests\n");
            return 3;
        }
    }
#if defined(__mos__)
    if (!o->buffer && !woz_hgr_stdout_is_local_console()) {
        hgrtest_write_str(2, "hgrtest: HGR requires a local console on stdout "
                             "(fd 1 SYS_FDSTAT 0x80..0x83)\n");
        return 3;
    }
#endif
    if (o->buffer) {
        if (woz_hgr_buffer_ops_init(&g_hgr_ops, &g_hgr_buffer_ctx,
                                    g_hgrtest_pages[0],
                                    g_hgrtest_pages[1]) != 0) {
            hgrtest_write_str(2, "hgrtest: buffer present ops init failed\n");
            return 3;
        }
    } else {
#if defined(__mos__)
        if (woz_hgr_switch_ops_init(&g_hgr_ops, &g_hgr_switch_ctx,
                                    &woz_hgr_hw_bus,
                                    g_hgrtest_pages[0],
                                    g_hgrtest_pages[1]) != 0) {
#else
        if (woz_hgr_switch_ops_init(&g_hgr_ops, &g_hgr_switch_ctx,
                                    &hgrtest_host_bus,
                                    g_hgrtest_pages[0],
                                    g_hgrtest_pages[1]) != 0) {
#endif
            hgrtest_write_str(2, "hgrtest: switch present ops init failed\n");
            return 3;
        }
    }
    g_hgr_stop_flag = 0;
    if (hgrtest_install_signals() != 0) {
        hgrtest_write_str(2, "hgrtest: signal setup failed\n");
        return 3;
    }
    rc = hgrtest_enter_display(&caps, &g_hgr_ops);
    if (rc != 0) {
        hgrtest_restore_signals();
        hgrtest_write_str(2, "hgrtest: HGR display enter failed (capability/guard)\n");
        return 3;
    }
    if (o->mode != HGRTEST_MODE_PATTERN && hgrtest_wzgl_open(o->mode) != 0) {
        hgrtest_leave_display();
        hgrtest_restore_signals();
        hgrtest_write_str(2, "hgrtest: WozGL CPU HGR backend init failed\n");
        return 3;
    }

    woz_init(&st);
    {
        uint16_t i;
        for (i = 0u; i < o->frames; ++i) {
            uint32_t sum = 0u;
            hgrtest_service_signals();
            if (hgrtest_stop_requested())
                break;
            rc = hgrtest_render_frame(o, i, &st, &sum);
            if (rc != 0)
                break;
            ++done;
            last_page = g_hgr_current_page;
            last_sum = sum;
            if (o->verify)
                hgrtest_emit_frame(i, last_page, last_sum);
            woz_advance(&st);
        }
    }
    if (rc != 0) {
        hgrtest_wzgl_close();
        hgrtest_leave_display();
        hgrtest_restore_signals();
        hgrtest_write_str(2, "hgrtest: frame render failed\n");
        return 3;
    }
    hgrtest_wzgl_close();
    if (o->dump_path && done > 0u) {
        if (hgrtest_dump_page(last_page, o->dump_path) != 0)
            dump_fail = 1;
    }
    hgrtest_leave_display();
    hgrtest_restore_signals();
    if (dump_fail) {
        hgrtest_write_str(2, "hgrtest: --dump write failed\n");
        return 4;
    }
    hgrtest_emit_stats(o, done);
    hgrtest_emit_done(o, done, last_page, last_sum);
    return 0;
}

int main(int argc, char **argv)
{
    hgrtest_opts_t opts;
    int rc;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        hgrtest_usage(1);
        return 0;
    }
    rc = hgrtest_parse_args(argc, argv, &opts);
    if (rc == 1) {
        hgrtest_usage(1);
        return 0;
    }
    if (rc != 0) {
        hgrtest_usage(2);
        return 2;
    }
    return hgrtest_exec(&opts);
}

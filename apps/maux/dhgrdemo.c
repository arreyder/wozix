/* dhgrdemo.c -- Native DHGR reference tool / rotating mesh harness (A2-4331).
 *
 * Compiles with host gcc (-Wall -Wextra -Werror) and LLVM-MOS 65C02
 * (mos-apple2-clang -Oz).  Modes:
 *   --mode mono-pattern   560x192 alternating Aux-0/Main pattern
 *   --mode color16-bars   140x192 canonical 16-colour bars
 *   --mode cube --frames N         rotating WozGL cube wireframe (560x192 mono)
 *   --mode torus32 --frames N      rotating WozGL torus32 wireframe
 *   --verify              CRC32 over visible Main + Aux-0, holes==0 assert
 *   --sim-buf             explicit offline host-buffer synthetic mode
 *
 * Fail-closed: without --sim-buf the kernel DHGR capability probe must
 * succeed (dhgr_profile=1 marker on 65C02, or WOZ_DHGR_PROFILE1=1 on HOST);
 * otherwise exit 3 EOPNOTSUPP before touching any page/softswitch.  All
 * rendering writes caller-owned 8192-byte Main/Aux buffers; zero screen-hole
 * writes; zero hardware softswitch writes in this phase (SYS_GFX_DHGR waits
 * for the kernel lease in Option C PR2/PR3).
 */
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#if defined(__mos__)
#include <maux.h>
#endif
#include "woz_dhgr.h"

enum { MODE_MONO = 0, MODE_BARS = 1, MODE_CUBE = 2, MODE_TORUS = 3 };

typedef struct {
    uint16_t frames;
    uint8_t mode;
    uint8_t verify;
    uint8_t sim_buf;
    uint8_t bad;
} demo_opts_t;

static uint8_t g_main[WOZ_DHGR_BYTES];
static uint8_t g_aux[WOZ_DHGR_BYTES];
static woz_dhgr_t g_d = { g_main, g_aux };

static int demo_streq(const char *a, const char *b)
{
    while (*b) {
        if (((unsigned char)*a & 0x7Fu) != (unsigned char)*b)
            return 0;
        a++; b++;
    }
    return ((unsigned char)*a & 0x7Fu) == 0u;
}

static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *put_hex32(char *p, uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    int sh;
    for (sh = 28; sh >= 0; sh -= 4)
        *p++ = hx[(v >> (unsigned int)sh) & 15u];
    return p;
}
static char *put_u16(char *p, unsigned int v)
{
    char t[6]; int n = 0;
    if (v == 0u) t[n++] = '0';
    else { while (v) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; } }
    while (n > 0) *p++ = t[--n];
    return p;
}
static void out_line(const char *s) { ssize_t n = write(1, s, strlen(s)); (void)n; }

static uint16_t demo_parse_u16(const char *s)
{
    uint16_t v = 0u;
    while (*s >= '0' && *s <= '9') {
        v = (uint16_t)(v * 10u + (uint16_t)(*s - '0'));
        s++;
    }
    return v;
}

static int demo_draw_frame(const demo_opts_t *o, uint16_t frame,
                           uint8_t ax, uint8_t ay, uint8_t az)
{
    int rc;
    if (o->mode == MODE_MONO) {
        rc = woz_dhgr_pattern_mono_alt(&g_d);
    } else if (o->mode == MODE_BARS) {
        rc = woz_dhgr_pattern_color16_bars(&g_d);
    } else if (o->mode == MODE_CUBE) {
        rc = woz_dhgr_wireframe_mesh(&g_d, WOZ_DHGR_MESH_CUBE, ax, ay, az);
    } else {
        rc = woz_dhgr_wireframe_mesh(&g_d, WOZ_DHGR_MESH_TORUS32, ax, ay, az);
    }
    if (rc != 0)
        return rc;
    if (o->verify) {
        if (!woz_dhgr_holes_zero_bank(g_main) || !woz_dhgr_holes_zero_bank(g_aux))
            return -WOZ_DHGR_EIO;
    }
    (void)frame;
    return 0;
}

static void demo_print_frame(const demo_opts_t *o, uint16_t frame, uint16_t nframes)
{
    char line[160]; char *p = line;
    const char *m = o->mode == MODE_MONO ? "mono-pattern" :
                    o->mode == MODE_BARS ? "color16-bars" :
                    o->mode == MODE_CUBE ? "cube" : "torus32";
    p = put_s(p, "DHGRDEMO_FRAME mode="); p = put_s(p, m);
    p = put_s(p, " frame="); p = put_u16(p, frame);
    p = put_s(p, " main_crc="); p = put_hex32(p, woz_dhgr_crc32_visible_bank(g_main));
    p = put_s(p, " aux_crc="); p = put_hex32(p, woz_dhgr_crc32_visible_bank(g_aux));
    p = put_s(p, " frames="); p = put_u16(p, nframes);
    *p++ = '\n'; *p = '\0';
    out_line(line);
}

int main(int argc, char **argv)
{
    demo_opts_t o;
    int i;
    uint16_t f;
    uint8_t ax = 0u, ay = 0u, az = 0u;
    woz_dhgr_caps_t caps;
    int rc;
    const char *m;

    memset(&o, 0, sizeof(o));
    o.mode = MODE_MONO;
    o.frames = 0u;
    for (i = 1; i < argc; ++i) {
        if (demo_streq(argv[i], "--sim-buf")) {
            o.sim_buf = 1u;
        } else if (demo_streq(argv[i], "--verify")) {
            o.verify = 1u;
        } else if (demo_streq(argv[i], "--mode") && i + 1 < argc) {
            const char *v = argv[++i];
            if (demo_streq(v, "mono-pattern")) o.mode = MODE_MONO;
            else if (demo_streq(v, "color16-bars")) o.mode = MODE_BARS;
            else if (demo_streq(v, "cube")) o.mode = MODE_CUBE;
            else if (demo_streq(v, "torus32")) o.mode = MODE_TORUS;
            else o.bad = 1u;
        } else if (demo_streq(argv[i], "--frames") && i + 1 < argc) {
            o.frames = demo_parse_u16(argv[++i]);
        } else {
            o.bad = 1u;
        }
    }
    if (o.bad) {
        out_line("usage: dhgrdemo --mode mono-pattern|color16-bars|cube|torus32 [--frames N] [--verify] [--sim-buf]\n");
        return 2;
    }
    if (o.frames == 0u)
        o.frames = 1u;
    if (o.frames > 64u)
        o.frames = 64u;
    if (o.mode != MODE_CUBE && o.mode != MODE_TORUS && o.frames == 1u) {
        /* keep single frame for static patterns */
        o.frames = 1u;
    }
    if (!o.sim_buf) {
        rc = woz_dhgr_probe_caps(&caps);
        if (rc != 0) {
            out_line("dhgrdemo: DHGR capability unavailable (EOPNOTSUPP)\n");
            return 3;
        }
    } else {
        woz_dhgr_caps_synthetic(&caps);
    }
    memset(g_main, 0, sizeof(g_main));
    memset(g_aux, 0, sizeof(g_aux));
    for (f = 0u; f < o.frames; ++f) {
        rc = demo_draw_frame(&o, f, ax, ay, az);
        if (rc != 0) {
            out_line("dhgrdemo: draw/verify failed (holes or geometry)\n");
            return 4;
        }
        demo_print_frame(&o, f, o.frames);
        ax = (uint8_t)(ax + 2u);
        ay = (uint8_t)(ay + 4u);
        az = (uint8_t)(az + 2u);
    }
    if (o.verify) {
        char line[200]; char *p = line;
        m = o.mode == MODE_MONO ? "mono-pattern" :
            o.mode == MODE_BARS ? "color16-bars" :
            o.mode == MODE_CUBE ? "cube" : "torus32";
        p = put_s(p, "DHGRDEMO_VERIFY mode="); p = put_s(p, m);
        p = put_s(p, " frames="); p = put_u16(p, o.frames);
        p = put_s(p, " main_crc="); p = put_hex32(p, woz_dhgr_crc32_visible_bank(g_main));
        p = put_s(p, " aux_crc="); p = put_hex32(p, woz_dhgr_crc32_visible_bank(g_aux));
        p = put_s(p, " holes=ok\n"); *p = '\0';
        out_line(line);
    }
    return 0;
}

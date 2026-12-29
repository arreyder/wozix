/* wozcube -- spinning 3D cube for Wozix (A2-4083, gh#93 Lane B).
 * Pure integer fixed-point, 80x24 VT/ANSI, diff-batched single write/frame.
 *   wozcube               interactive until q/ESC
 *   wozcube --frames N    render N frames, print WOZCUBE_DONE, exit 0
 *   wozcube --ascii       plain rows/frame (--frames mode; no ANSI)
 *   wozcube -h|--help     usage, exit 0; bad args exit 2
 *   --engine cpu|wpu|auto geometry provider (A2-4106): wpu is forced and
 *                         exits 3 with a reason if unavailable; auto probes
 *                         Slot-1 wpu_rt (module 0xA2C3) and falls back to cpu
 *   --mesh cube|icosa|torus32|mesh64  (default cube)
 * Keys: q/ESC quit, space pause/step, +/- speed, a axes, r reset,
 *       w/e toggle CPU<->WPU at the same pose, m cycle mesh.
 * Rendering goes through the WozGL facade (wozgl.h, gh#70). */
#include <string.h>
#include <unistd.h>
#if defined(__mos__) || defined(__MOS__) || defined(__llvm_mos__)
#include <termios.h>
#include <kstat.h>
#include <maux.h>
#else
#include <termios.h>
#include <time.h>
#include <poll.h>
#include <errno.h>
#endif
#include "cli_help.h"
#include "tui_diff.h"
#include "wozcube_core.h"
#include "wozcube_ascii.h"
#include "wozgl.h"
#include "wozgl_wpu.h"

/* Frame rows now live in the ASCII backend buffer (A2-4088). */
static char outbuf[2176];
static tui_diff_t diffc;

static void usage(int fd)
{
    const char *u = "usage: wozcube [--frames N] [--backend ascii|--ascii] [--engine cpu|wpu|auto]\n"
                    "               [--mesh cube|icosa|torus32|mesh64]\n"
                    "  backends: ascii (80x24; --backend ascii = diff ANSI, --ascii = plain)\n"
                    "  (interactive) q quit, space pause, +/- speed, a axes, r reset,\n"
                    "  w/e CPU<->WPU (same pose), m next mesh\n";
    (void)write(fd, u, strlen(u));
}
static unsigned long now_ticks(void)
{
#if defined(__mos__) || defined(__MOS__) || defined(__llvm_mos__)
    struct maux_tickinfo ti;
    return maux_tick(&ti) == 0 ? ti.ticks : 0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)ts.tv_sec * 60UL + (unsigned long)(ts.tv_nsec / 16666666UL);
#endif
}
static int put_str(const char *s) { return (int)write(1, s, strlen(s)); }

/* Wait up to ticks (60Hz) for a key: the key, or -1 for none. Follows
 * top.c key_within: console poll may fail EINVAL on some kernels, in
 * which case pacing still advances via the deadline poll. */
static int wait_key(unsigned ticks)
{
    unsigned char c;
#if defined(__mos__) || defined(__MOS__) || defined(__llvm_mos__)
    struct maux_tickinfo ti;
    int r;
    if (maux_tick(&ti) != 0) return -1;
    r = maux_poll(1, ti.ticks + ticks);
    if (r > 0 && read(0, &c, 1) == 1) return c;
    return -1;
#else
    struct pollfd pfd;
    int r;
    unsigned timeout_ms = ticks * 1000U / 60U;
    if (timeout_ms > 30000U) timeout_ms = 30000U; /* int16-safe clamp (A2-1553) */
    pfd.fd = 0; pfd.events = POLLIN; pfd.revents = 0;
    r = poll(&pfd, 1, (int)timeout_ms);
    if (r > 0 && (pfd.revents & POLLIN) && read(0, &c, 1) == 1) return c;
    (void)errno;
    return -1;
#endif
}

/* Batched diff emit: one write() per frame. A2-4088 optimization:
 * 2-digit row LUT (no per-row division/mod for ESC[row;colH), one
 * strlen per emitted row, and ESC[K only when the row is shorter
 * than 80 cols (full rows already overwrite every cell). Unchanged
 * rows are still suppressed by tui_diff_take's dirty-row cache. */
static const char woz_row2[25][2] = {
    {'0','1'},{'0','2'},{'0','3'},{'0','4'},{'0','5'},{'0','6'},{'0','7'},{'0','8'},{'0','9'},
    {'1','0'},{'1','1'},{'1','2'},{'1','3'},{'1','4'},{'1','5'},{'1','6'},{'1','7'},{'1','8'},{'1','9'},
    {'2','0'},{'2','1'},{'2','2'},{'2','3'},{'2','4'}};
static void emit_diff(void)
{
    int n = 0, r;
    tui_diff_begin(&diffc, 0, 0);
    for (r = 0; r < WOZ_ROWS; r++) {
        if (tui_diff_take(&diffc, r, woz_ascii_buf[r])) {
            char esc[8]; int m = 0;
            size_t len = strlen(woz_ascii_buf[r]);
            esc[m++] = '\033'; esc[m++] = '[';
            esc[m++] = woz_row2[r][0]; esc[m++] = woz_row2[r][1];
            esc[m++] = ';'; esc[m++] = '1'; esc[m++] = 'H';
            if (n + m + (int)len + 4 < (int)sizeof outbuf) {
                memcpy(outbuf + n, esc, (size_t)m); n += m;
                memcpy(outbuf + n, woz_ascii_buf[r], len); n += (int)len;
                if (len < WOZ_COLS) {
                    outbuf[n++] = '\033'; outbuf[n++] = '['; outbuf[n++] = 'K';
                }
            }
        }
    }
    (void)tui_diff_end(&diffc, WOZ_ROWS);
    if (n) (void)write(1, outbuf, (size_t)n);
}
static void emit_ascii(void)
{
    int n = 0, r;
    for (r = 0; r < WOZ_ROWS; r++) {
        size_t len = strlen(woz_ascii_buf[r]);
        if (n + (int)len + 1 < (int)sizeof outbuf) {
            memcpy(outbuf + n, woz_ascii_buf[r], len); n += (int)len;
            outbuf[n++] = '\n';
        }
    }
    if (n) (void)write(1, outbuf, (size_t)n);
}
/* Build the HUD line (same text as core woz_render row 23). */
static void fmt_u32(char *p, uint32_t v)
{
    char tmp[12]; int n = 0, k;
    if (!v) tmp[n++] = '0';
    while (v) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (k = n - 1; k >= 0; k--) *p++ = tmp[k];
    *p = '\0';
}
static char *cat_s(char *p, const char *s, const char *end)
{
    while (*s && p < end) *p++ = *s++;
    return p;
}
static char *cat_fx(char *p, unsigned fx, const char *end)
{
    char t[12];
    fmt_u32(t, fx / 10u); p = cat_s(p, t, end);
    if (p + 2 <= end) { *p++ = '.'; *p++ = (char)('0' + (fx % 10u)); }
    return p;
}

/* ---- A2-4106 engine/mesh state ---- */
enum { ENG_CPU = 0, ENG_WPU = 1, ENG_AUTO = 2 };
static uint8_t g_mesh, g_req_engine, g_wpu_reason;
static wz_mesh_t g_handle[WPU_GEOM_MESH_COUNT];
static unsigned g_fps[WPU_GEOM_MESH_COUNT][2]; /* sampled fps x10 per engine */
static int g_ascii;

static void present_cb(void) { if (g_ascii) emit_ascii(); else emit_diff(); }

/* HUD: "WOZCUBE frame=N fps=X.X torus32 ENG:WPU x3.1 [w]eng [m]esh [q]uit" */
static void woz_build_hud(char *buf, const woz_state_t *s, unsigned fps_x10)
{
    char *p = buf, *end = buf + WOZ_COLS, t[12];
    p = cat_s(p, "WOZCUBE frame=", end);
    fmt_u32(t, s->frame); p = cat_s(p, t, end);
    p = cat_s(p, " fps=", end); p = cat_fx(p, fps_x10, end);
    p = cat_s(p, " ", end); p = cat_s(p, wpu_geom_meshes[g_mesh].name, end);
    p = cat_s(p, wz.engine == WZ_GEOM_WPU ? " ENG:WPU" : " ENG:CPU", end);
    if (g_req_engine == ENG_AUTO && g_wpu_reason != WZW_OK) {
        p = cat_s(p, "(", end); p = cat_s(p, wzw_reason_names[g_wpu_reason], end);
        p = cat_s(p, ")", end);
    }
    if (g_fps[g_mesh][0] && g_fps[g_mesh][1]) {
        unsigned r = (unsigned)((g_fps[g_mesh][1] * 10UL) / g_fps[g_mesh][0]);
        p = cat_s(p, " x", end); p = cat_fx(p, r, end);
    }
    p = cat_s(p, s->axes ? " [w]eng [m]esh [q]uit" : " XY [w]eng [m]esh [q]uit", end);
    *p = '\0';
}
/* One frame through WozGL. Returns WZ_OK or WZ_ERR_GEOM (WPU failed). */
static int woz_frame(const woz_state_t *s, unsigned fps_x10)
{
    char hud[WOZ_COLS + 1];
    int rc;
    wzClear();
    wzLoadIdentity();
    (void)wzTranslatex(0, 0, 0);
    (void)wzRotatex(s->ax, 1, 0, 0);
    (void)wzRotatex(s->ay, 0, 1, 0);
    (void)wzRotatex(s->az, 0, 0, 1);
    wzColor3ub(255, 255, 255);
    rc = wzDrawMesh(g_handle[g_mesh], WZ_LINES);
    if (rc != WZ_OK) return rc;
    woz_build_hud(hud, s, fps_x10);
    woz_ascii_set_hud(hud);
    wzSwapBuffers();
    return WZ_OK;
}
static int die3(const char *why)
{
    (void)put_str("");
    (void)write(2, "wozcube: --engine wpu unavailable: ", 35);
    (void)write(2, why, strlen(why));
    (void)write(2, "\n", 1);
    return 3;
}
/* Pull --engine/--mesh out of argv (rest goes to woz_parse). 0 ok, 2 bad. */
static int parse_ext(int *argc, char **argv)
{
    int i, o = 1;
    g_req_engine = ENG_CPU; g_mesh = 0;
    for (i = 1; i < *argc; i++) {
        if (woz_streq(argv[i], "--engine") || woz_streq(argv[i], "--mesh")) {
            int is_eng = woz_streq(argv[i], "--engine");
            const char *v;
            uint8_t k, ok = 0;
            if (i + 1 >= *argc) return 2;
            v = argv[++i];
            if (is_eng) {
                if (woz_streq(v, "cpu")) { g_req_engine = ENG_CPU; ok = 1; }
                else if (woz_streq(v, "wpu")) { g_req_engine = ENG_WPU; ok = 1; }
                else if (woz_streq(v, "auto")) { g_req_engine = ENG_AUTO; ok = 1; }
            } else {
                for (k = 0; k < WPU_GEOM_MESH_COUNT; k++)
                    if (woz_streq(v, wpu_geom_meshes[k].name)) { g_mesh = k; ok = 1; }
            }
            if (!ok) return 2;
            continue;
        }
        argv[o++] = argv[i];
    }
    *argc = o;
    return 0;
}

int main(int argc, char **argv)
{
    uint32_t frames = 0; int has_frames = 0, pr;
    const char *backend_name = NULL;
    const woz_backend_t *be = &woz_ascii_backend;
    woz_state_t st;
    unsigned long t0, t1;
    uint32_t done = 0;
    uint8_t k;

    if (cli_help(argc, argv, CLI_H_PLAIN)) { usage(1); return 0; }
    if (parse_ext(&argc, argv) != 0) { usage(2); return 2; }
    pr = woz_parse(argc, argv, &frames, &has_frames, &g_ascii, &backend_name);
    if (pr == 1) { usage(1); return 0; }
    if (pr != 0) { usage(2); return 2; }
    if (backend_name && !woz_streq(backend_name, "ascii")) {
        const char *bad = "wozcube: unknown backend; supported backends: ascii\n";
        (void)write(2, bad, strlen(bad));
        return 2;
    }
    if (wzInit(be, present_cb, g_ascii ? "plain-rows" : "ansi-diff") != WZ_OK)
        return 2;
    for (k = 0; k < WPU_GEOM_MESH_COUNT; k++)
        g_handle[k] = wzUploadMesh(wpu_geom_meshes[k].nv, wpu_geom_meshes[k].v,
                                   wpu_geom_meshes[k].ne, wpu_geom_meshes[k].e);
    g_wpu_reason = WZW_ABSENT;
    if (g_req_engine != ENG_CPU) {
        g_wpu_reason = (uint8_t)wzw_attach();
        if (g_wpu_reason == WZW_OK) (void)wzSetGeometry(WZ_GEOM_WPU);
        else if (g_req_engine == ENG_WPU) return die3(wzw_reason_names[g_wpu_reason]);
    }

    woz_init(&st);
    tui_diff_reset(&diffc);
    t0 = now_ticks();

    if (has_frames) {
        uint32_t i;
        for (i = 0; i < frames; i++) {
            uint32_t el = (uint32_t)(now_ticks() - t0);
            unsigned fx = el ? (unsigned)((i * 600UL) / el) : 0;
            if (woz_frame(&st, fx) != WZ_OK) {
                if (g_req_engine == ENG_WPU) { wzw_detach(); return die3("WPU_ERROR"); }
                g_wpu_reason = WZW_ERROR; wzw_detach();
                if (woz_frame(&st, fx) != WZ_OK) return 2;
            }
            woz_advance(&st);
        }
        done = frames;
        t1 = now_ticks();
        {
            uint32_t el = (uint32_t)(t1 - t0);
            unsigned fx = el ? (unsigned)((done * 600UL) / el) : 0;
            char line[200]; char *p = line, *end = line + sizeof line - 2;
            wz_caps_t c;
            wzGetCaps(&c);
            p = cat_s(p, "WOZCUBE_DONE frames=", end);
            fmt_u32(p, done); p += strlen(p);
            p = cat_s(p, " ticks=", end);
            fmt_u32(p, el); p += strlen(p);
            p = cat_s(p, " fps=", end); p = cat_fx(p, fx, end);
            p = cat_s(p, "\nWOZCUBE_STATS mesh=", end);
            p = cat_s(p, wpu_geom_meshes[g_mesh].name, end);
            p = cat_s(p, " geom=", end); p = cat_s(p, c.geom, end);
            p = cat_s(p, " raster=", end); p = cat_s(p, c.raster, end);
            p = cat_s(p, " present=", end); p = cat_s(p, c.present, end);
            p = cat_s(p, " wpu=", end); p = cat_s(p, wzw_reason_names[g_wpu_reason], end);
            p = cat_s(p, " bytes_in=", end); fmt_u32(p, wz.st.bytes_in); p += strlen(p);
            p = cat_s(p, " bytes_out=", end); fmt_u32(p, wz.st.bytes_out); p += strlen(p);
            *p++ = '\n'; *p = '\0';
            (void)put_str(line);
        }
        wzw_detach();
        wzShutdown();
        return 0;
    }

    /* Interactive: raw tty if available, restore on every exit path. */
    {
        struct termios orig, raw;
        int tty = tcgetattr(0, &orig) == 0;
        int paused = 0, rc = 0;
        uint32_t seg_f = 0; unsigned long seg_t = t0;
        if (tty) {
            raw = orig;
            raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
            (void)tcsetattr(0, TCSANOW, &raw);
            (void)put_str("\033[?25l\033[H\033[2J");
        }
        for (;;) {
            int c;
            unsigned long now = now_ticks();
            uint32_t el = (uint32_t)(now - seg_t);
            unsigned fx = el ? (unsigned)((seg_f * 600UL) / el) : 0;
            unsigned delay = paused ? 30u : (12u / st.step + 1u);
            if (seg_f >= 8 && fx) g_fps[g_mesh][wz.engine == WZ_GEOM_WPU] = fx;
            if (woz_frame(&st, fx) != WZ_OK) {
                if (g_req_engine == ENG_WPU) { rc = 3; break; }
                g_wpu_reason = WZW_ERROR; wzw_detach();
                seg_f = 0; seg_t = now_ticks();
                continue;
            }
            seg_f++;
            if (!tty) break; /* not a tty: one frame, exit cleanly */
            c = wait_key(delay);
            if (c == 'q' || c == 'Q' || c == 27) break;
            if (c == ' ') { paused = !paused; if (!paused) woz_advance(&st); }
            else if (c == '+' && st.step < 16) st.step++;
            else if (c == '-' && st.step > 1) st.step--;
            else if (c == 'a' || c == 'A') st.axes = !st.axes;
            else if (c == 'r' || c == 'R') { woz_reset(&st); t0 = now_ticks(); seg_f = 0; seg_t = t0; }
            else if (c == 'w' || c == 'W' || c == 'e' || c == 'E') {
                /* same pose: st (ax, ay, az) untouched */
                if (wz.engine == WZ_GEOM_WPU) (void)wzSetGeometry(WZ_GEOM_CPU);
                else {
                    if (wz.wpu == NULL) {
                        g_wpu_reason = (uint8_t)wzw_attach();
                        if (g_req_engine == ENG_CPU) g_req_engine = ENG_AUTO;
                    }
                    (void)wzSetGeometry(WZ_GEOM_WPU);
                }
                seg_f = 0; seg_t = now_ticks();
            } else if (c == 'm' || c == 'M') {
                g_mesh = (uint8_t)((g_mesh + 1u) % WPU_GEOM_MESH_COUNT);
                seg_f = 0; seg_t = now_ticks();
            }
            else if (!paused) woz_advance(&st);
        }
        if (tty) {
            (void)tcsetattr(0, TCSANOW, &orig);
            (void)put_str("\033[?25h\n");
        }
        wzw_detach();
        wzShutdown();
        if (rc == 3) return die3("WPU_ERROR");
        return 0;
    }
}

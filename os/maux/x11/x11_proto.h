/* x11_proto.h -- clean-room X11R6 core wire protocol (A2-666).
 *
 * Pure C, no allocation, little-endian ('l') only: the Apple II speaks the
 * protocol directly, so every request is built into a caller buffer and every
 * event is decoded from the fixed 32-byte core form. There is no Xlib here,
 * and no dependency on the SDK, so the host tests encode exactly the bytes the
 * target sends.
 *
 * Wire rules this file implements:
 *   - a request is opcode(1), data(1), length(2), then fields, padded to a
 *     4-byte boundary; the length field counts 4-byte units including the
 *     4-byte header;
 *   - coordinates and sizes are unsigned 16-bit, resource ids unsigned 32-bit,
 *     all little-endian;
 *   - a reply/event is a fixed 32 bytes for the core events decoded here.
 */
#ifndef MAUX_X11_PROTO_H
#define MAUX_X11_PROTO_H

#include <stdint.h>
#include <string.h>

/* Opcodes used by libx11-lite (core protocol). */
#define X11_CreateWindow     1
#define X11_MapWindow        8
#define X11_CreateGC        55
#define X11_ChangeGC        56
#define X11_ClearArea       61
#define X11_PolyLine        65
#define X11_PolyRectangle   67
#define X11_PolyFillRect    70
#define X11_ImageText8      76
#define X11_ChangeProperty  18
#define X11_GetInputFocus   43
#define X11_AllocColor      84
#define X11_QueryPointer    38

/* Core event codes. */
#define X11_EV_KeyPress        2
#define X11_EV_ButtonPress     4
#define X11_EV_Expose         12
#define X11_EV_ConfigureNotify 22

/* Values/classes/masks we use. */
#define X11_CopyFromParent 0
#define X11_InputOutput    1
#define X11_CoordModeOrigin 0

/* ChangeProperty: mode and the two predeclared atoms (core protocol section
 * 5, "Predefined Atoms") we need for WM_NAME. Nothing has to be interned. */
#define X11_PropModeReplace 0
#define X11_Atom_STRING     31
#define X11_Atom_WM_NAME    39
/* A2-1379: the WM_NORMAL_HINTS property carries the fixed terminal size so a
 * window manager keeps the 80x24 window from being resized. */
#define X11_Atom_WM_NORMAL_HINTS 40
#define X11_Atom_WM_SIZE_HINTS   41
#define X11_HINT_PMinSize   0x00000010u
#define X11_HINT_PMaxSize   0x00000020u
#define X11_GC_Foreground  0x00000004u
#define X11_GC_Background  0x00000008u
#define X11_GC_LineWidth   0x00000010u
#define X11_GC_Font        0x00004000u
#define X11_GC_GraphicsExposures 0x00010000u

/* CreateWindow value-mask bits we send (X11 protocol, "Window Attributes").
 * The value list is one 4-byte word per set bit, in bit order. */
#define X11_CW_BackPixel   0x00000002u
#define X11_CW_EventMask   0x00000800u
#define X11_EV_MASK_KeyPress   0x00000001u   /* KeyPressMask */
#define X11_EV_MASK_Exposure   0x00008000u   /* ExposureMask */
#define X11_EV_MASK_Structure  0x00020000u   /* StructureNotifyMask (A2-1379) */

#define X11_MAX_EVENT 32

/* One decoded core event. Fields are only meaningful for its type. */
struct x11_event {
    unsigned char type;
    unsigned char detail;      /* keycode / button */
    unsigned short seq;
    uint32_t window;           /* event or expose window */
    uint32_t root;
    int16_t x, y;              /* event_x/event_y (or expose x/y) */
    unsigned short width, height;
    unsigned short count;      /* Expose: remaining exposes */
    unsigned short state;      /* key/button modifier state */
    unsigned char keycode_mask; /* KeyPress: 1 when detail is a printable key */
    unsigned char error_code;  /* type 0 (X11 error): the error code, byte 1 */
    unsigned char major_opcode;/* type 0 (X11 error): the major opcode, byte 10 */
};

/* The window = pad4(n) helpers. */
#define X11_PAD4(n) (((n) + 3u) & ~3u)

/* ---- connection setup ---- */
struct x11_setup {
    unsigned short major, minor;
    uint32_t release;
    uint32_t id_base;
    uint32_t id_mask;
    unsigned short motion_buffer;
    unsigned short max_request_len;   /* in 4-byte units */
    unsigned char min_keycode, max_keycode;
    unsigned char nformats;
    unsigned char nscreens;
    unsigned short vendor_len;
    uint32_t root;                    /* screen 0 */
    uint32_t default_colormap;
    uint32_t white_pixel, black_pixel;
    unsigned short width_px, height_px;
    unsigned short root_depth;
};

/* DISPLAY parsing: "host:display[.screen]", ":0", "203.0.113.10:0".
 * Fills host (NUL-terminated) and the TCP port 6000 + display. Returns 1 on a
 * usable string, 0 otherwise. A missing host means "localhost". */
int x11_parse_display(const char *display, char *host, int hostcap,
                      int *display_num, int *port);

/* A "12ab34..." or "MIT-MAGIC-COOKIE-1" hex key -> binary. Returns the byte
 * count, or -1. */
int x11_auth_decode(const char *hex, unsigned char *out, int cap);

/* Encode the connection setup request. authname/authdata may be empty.
 * Returns the request length, or -1 when cap is too small. */
int x11_build_setup(const char *authname, const unsigned char *authdata, int authlen,
                    unsigned char *out, int cap);

/* Parse a setup reply. ok=1 is returned for success (and the fields are
 * filled); 0 for a failure reply (reason copied to err, when given). */
int x11_parse_setup(const unsigned char *p, int len, struct x11_setup *out,
                    char *err, int errcap);

/* ---- core requests (each returns the padded request length, or -1) ---- */
int x11_req_create_window(unsigned char *out, int cap, uint32_t wid, uint32_t parent,
                          int x, int y, unsigned w, unsigned h, unsigned border,
                          unsigned char depth, uint32_t visual, uint32_t valuemask,
                          const uint32_t *values);
int x11_req_map_window(unsigned char *out, int cap, uint32_t wid);
int x11_req_set_wm_name(unsigned char *out, int cap, uint32_t wid,
                        const char *title, int len);
int x11_req_set_wm_normal_hints(unsigned char *out, int cap, uint32_t wid,
                                unsigned w, unsigned h);
int x11_req_create_gc(unsigned char *out, int cap, uint32_t gc, uint32_t drawable,
                      uint32_t valuemask, uint32_t fg, uint32_t bg, unsigned linewidth);
int x11_req_change_gc(unsigned char *out, int cap, uint32_t gc,
                      uint32_t valuemask, uint32_t value);
int x11_req_clear_area(unsigned char *out, int cap, uint32_t wid, int exposures,
                       int x, int y, unsigned w, unsigned h);
int x11_req_poly_line(unsigned char *out, int cap, uint32_t drawable, uint32_t gc,
                      const short *pts, int npoints);
int x11_req_poly_rectangle(unsigned char *out, int cap, uint32_t drawable, uint32_t gc,
                           int fill, const short *rects, int nrects);
int x11_req_image_text8(unsigned char *out, int cap, uint32_t drawable, uint32_t gc,
                        int x, int y, const char *s);
int x11_req_image_text8_n(unsigned char *out, int cap, uint32_t drawable, uint32_t gc,
                          int x, int y, const char *s, int n);
int x11_req_query_pointer(unsigned char *out, int cap, uint32_t wid);
int x11_req_get_input_focus(unsigned char *out, int cap);

/* ---- event decoding ---- */
/* Decode one 32-byte event. Returns the event type (>= 0), or -1 when the
 * buffer is shorter than 32 bytes. */
int x11_decode_event(const unsigned char *ev, int len, struct x11_event *out);

/* Little-endian helpers (the Apple and every X server we talk to are LE at the
 * wire level; the C code stays byte-explicit so a future big-endian target
 * would only need these). */
static inline void x11_put16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}
static inline void x11_put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}
static inline unsigned x11_get16(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}
static inline uint32_t x11_get32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#endif /* MAUX_X11_PROTO_H */

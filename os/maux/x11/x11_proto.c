/* x11_proto.c -- X11R6 core wire encoding/decoding (A2-666). Pure C. */
#include "x11_proto.h"

int x11_parse_display(const char *display, char *host, int hostcap,
                      int *display_num, int *port)
{
    const char *c, *colon;
    int n = 0, disp = 0, digits = 0;

    if (!display || !*display || !host || hostcap < 2)
        return 0;
    colon = strrchr(display, ':');
    if (!colon)
        return 0;                       /* "@host" (unix socket) is not supported */
    for (c = display; c < colon && n < hostcap - 1; c++)
        host[n++] = *c;
    host[n] = '\0';
    if (n == 0) {
        strcpy(host, "localhost");      /* ":0" means the local display */
        n = 9;
    }
    (void)n;
    c = colon + 1;
    for (; *c >= '0' && *c <= '9'; c++) {
        disp = disp * 10 + (*c - '0');
        if (++digits > 5 || 6000 + disp > 65535)
            return 0;                   /* the port must fit in 16 bits */
    }
    if (!digits)
        return 0;
    if (*c == '.') {                    /* the screen suffix is accepted, ignored */
        c++;
        digits = 0;
        for (; *c >= '0' && *c <= '9'; c++)
            digits++;
        if (!digits)
            return 0;
    }
    if (*c != '\0')
        return 0;
    if (display_num)
        *display_num = disp;
    if (port)
        *port = 6000 + disp;
    return 1;
}

int x11_auth_decode(const char *hex, unsigned char *out, int cap)
{
    int n = 0, hi = -1;

    if (!hex)
        return -1;
    for (; *hex; hex++) {
        int v;
        if (*hex == ' ' || *hex == '\t')
            continue;
        if (*hex >= '0' && *hex <= '9') v = *hex - '0';
        else if (*hex >= 'a' && *hex <= 'f') v = *hex - 'a' + 10;
        else if (*hex >= 'A' && *hex <= 'F') v = *hex - 'A' + 10;
        else return -1;
        if (hi < 0) hi = v;
        else {
            if (n >= cap) return -1;
            out[n++] = (unsigned char)((hi << 4) | v);
            hi = -1;
        }
    }
    return hi < 0 ? n : -1;
}

int x11_build_setup(const char *authname, const unsigned char *authdata, int authlen,
                    unsigned char *out, int cap)
{
    int nlen = authname ? (int)strlen(authname) : 0;
    int pad1, pad2, total;

    if (authlen < 0)
        return -1;
    pad1 = (int)X11_PAD4(nlen) - nlen;
    pad2 = (authlen + 3) & ~3;
    pad2 -= authlen;
    total = 12 + X11_PAD4(nlen) + (int)X11_PAD4(authlen);
    if (total > cap)
        return -1;
    out[0] = 0x6C;                      /* little-endian */
    out[1] = 0;
    x11_put16(out + 2, 11);             /* major */
    x11_put16(out + 4, 0);              /* minor */
    x11_put16(out + 6, (unsigned)nlen);
    x11_put16(out + 8, (unsigned)authlen);
    x11_put16(out + 10, 0);
    if (nlen)
        memcpy(out + 12, authname, (size_t)nlen);
    memset(out + 12 + nlen, 0, (size_t)pad1);
    if (authlen > 0 && authdata)
        memcpy(out + 12 + X11_PAD4(nlen), authdata, (size_t)authlen);
    memset(out + 12 + X11_PAD4(nlen) + authlen, 0, (size_t)pad2);
    return total;
}

int x11_parse_setup(const unsigned char *p, int len, struct x11_setup *out,
                    char *err, int errcap)
{
    int hl, off, nformats;
    int scr;                            /* the screen block is 40 bytes */

    if (len < 8)
        return 0;
    if (p[0] != 1) {                    /* 0 = failed */
        if (err && errcap > 0) {
            int n = len - 8;
            if (n > errcap - 1)
                n = errcap - 1;
            if (n > 0)
                memcpy(err, p + 8, (size_t)n);
            err[n > 0 ? n : 0] = '\0';
        }
        return 0;
    }
    if (len < 40)
        return 0;
    memset(out, 0, sizeof *out);
    out->major = (unsigned short)x11_get16(p + 2);
    out->minor = (unsigned short)x11_get16(p + 4);
    if (out->major != 11)
        return 0;                       /* only X11 is spoken here */
    hl = (int)x11_get16(p + 6) * 4;
    if (hl < 0 || 8 + hl > len)
        return 0;
    out->release = x11_get32(p + 8);
    out->id_base = x11_get32(p + 12);
    out->id_mask = x11_get32(p + 16);
    out->motion_buffer = (unsigned short)x11_get16(p + 20);
    out->vendor_len = (unsigned short)x11_get16(p + 24);
    out->max_request_len = (unsigned short)x11_get16(p + 26);
    out->min_keycode = p[34]; out->max_keycode = p[35];
    out->nscreens = p[28];
    nformats = p[29];
    out->nformats = (unsigned char)nformats;
    if (out->nscreens < 1)
        return 0;
    /* header(40) + padded vendor + nformats * 8 (a FORMAT is 8 bytes) */
    off = 40 + (int)X11_PAD4(out->vendor_len) + nformats * 8;
    scr = off;
    if (scr + 40 > len)
        return 0;
    out->root = x11_get32(p + scr + 0);
    out->default_colormap = x11_get32(p + scr + 4);
    out->white_pixel = x11_get32(p + scr + 8);
    out->black_pixel = x11_get32(p + scr + 12);
    out->width_px = (unsigned short)x11_get16(p + scr + 20);
    out->height_px = (unsigned short)x11_get16(p + scr + 22);
    out->root_depth = p[scr + 38];
    return 1;
}

/* --- request builders --- */
static int hdr(unsigned char *out, int cap, int op, int databyte, int extra)
{
    int total = 4 + extra;
    int padded = (int)X11_PAD4(total);
    if (padded > cap)
        return -1;
    out[0] = (unsigned char)op;
    out[1] = (unsigned char)databyte;
    x11_put16(out + 2, (unsigned)(padded / 4));
    return padded;
}

/* Number of set bits in a 32-bit mask. Written as a loop, not __builtin_, so
 * the same code runs on the host and on the 6502. */
static int x11_popcount32(uint32_t v)
{
    int n = 0;
    while (v) {
        n += (int)(v & (uint32_t)1);
        v >>= 1;
    }
    return n;
}

/* CreateWindow (opcode 1). The request is the 4-byte header plus 28 fixed
 * bytes plus one 4-byte word per bit set in valuemask, in bit order, so the
 * length field is 8 + popcount(valuemask) words (A2-680: the old code added
 * the 4-byte header twice and sent 9 words for a valuemask of 0, which real
 * Xwayland rejects with BadLength). values may be NULL only when valuemask
 * is 0. */
int x11_req_create_window(unsigned char *out, int cap, uint32_t wid, uint32_t parent,
                          int x, int y, unsigned w, unsigned h, unsigned border,
                          unsigned char depth, uint32_t visual, uint32_t valuemask,
                          const uint32_t *values)
{
    int nvals = x11_popcount32(valuemask), i;
    int padded = 32 + nvals * 4;        /* header + fixed fields + value list */
    if (padded > cap)
        return -1;
    if (nvals > 0 && values == 0)
        return -1;
    out[0] = X11_CreateWindow;
    out[1] = depth;
    x11_put16(out + 2, (unsigned)(padded / 4));
    x11_put32(out + 4, wid);
    x11_put32(out + 8, parent);
    x11_put16(out + 12, (unsigned)x);
    x11_put16(out + 14, (unsigned)y);
    x11_put16(out + 16, w);
    x11_put16(out + 18, h);
    x11_put16(out + 20, border);
    x11_put16(out + 22, X11_InputOutput);
    x11_put32(out + 24, visual == 0 ? X11_CopyFromParent : visual);
    x11_put32(out + 28, valuemask);
    for (i = 0; i < nvals; i++)
        x11_put32(out + 32 + i * 4, values[i]);
    return padded;
}

/* ChangeProperty (18) for WM_NAME, so a window manager can label the window.
 * Real Xwayland + KDE showed "(has no name)" in the taskbar without it
 * (A2-683). Layout: 24-byte header + the title padded to a 4-byte boundary,
 * with the data length counted in format units (8-bit here) exactly as the
 * protocol requires. WM_NAME (39) and STRING (31) are predefined atoms. */
int x11_req_set_wm_name(unsigned char *out, int cap, uint32_t wid,
                        const char *title, int len)
{
    int padded = (len + 3) & ~3;
    if (len < 0 || len > 0x10000 || 24 + padded > cap)
        return -1;
    out[0] = X11_ChangeProperty;
    out[1] = X11_PropModeReplace;
    x11_put16(out + 2, (unsigned)(6 + padded / 4));
    x11_put32(out + 4, wid);
    x11_put32(out + 8, X11_Atom_WM_NAME);
    x11_put32(out + 12, X11_Atom_STRING);
    out[16] = 8;                    /* format: one byte per element */
    out[17] = out[18] = out[19] = 0;
    x11_put32(out + 20, (uint32_t)len);
    memset(out + 24, 0, (size_t)padded);
    if (len > 0)
        memcpy(out + 24, title, (size_t)len);
    return 24 + padded;
}

/* A2-1379: a WM_SIZE_HINTS (WM_NORMAL_HINTS) with PMinSize|PMaxSize pins the
 * window to one size. Five 32-bit words: flags, min_w, min_h, max_w, max_h;
 * a trailing zero field is legal to omit, so 20 bytes is the whole value. */
int x11_req_set_wm_normal_hints(unsigned char *out, int cap, uint32_t wid,
                                unsigned w, unsigned h)
{
    if (24 + 20 > cap)
        return -1;
    out[0] = X11_ChangeProperty;
    out[1] = X11_PropModeReplace;
    x11_put16(out + 2, 11);                 /* 24 + 20 bytes, in 4-byte units */
    x11_put32(out + 4, wid);
    x11_put32(out + 8, X11_Atom_WM_NORMAL_HINTS);
    x11_put32(out + 12, X11_Atom_WM_SIZE_HINTS);
    out[16] = 32;                           /* format: 32-bit elements */
    out[17] = out[18] = out[19] = 0;
    x11_put32(out + 20, 5);                 /* five 32-bit words follow */
    x11_put32(out + 24, X11_HINT_PMinSize | X11_HINT_PMaxSize);
    x11_put32(out + 28, w);                 /* the terminal is one fixed size: */
    x11_put32(out + 32, h);                 /* min and max share w/h */
    x11_put32(out + 36, w);
    x11_put32(out + 40, h);
    return 44;
}

int x11_req_map_window(unsigned char *out, int cap, uint32_t wid)
{
    int padded = hdr(out, cap, X11_MapWindow, 0, 4);
    if (padded < 0)
        return -1;
    x11_put32(out + 4, wid);
    return padded;
}

int x11_req_create_gc(unsigned char *out, int cap, uint32_t gc, uint32_t drawable,
                      uint32_t valuemask, uint32_t fg, uint32_t bg, unsigned linewidth)
{
    int nvals = 0, padded;
    if (valuemask & X11_GC_Foreground) nvals++;
    if (valuemask & X11_GC_Background) nvals++;
    if (valuemask & X11_GC_LineWidth) nvals++;
    padded = (int)X11_PAD4(4 + 12 + nvals * 4);
    if (padded > cap)
        return -1;
    out[0] = X11_CreateGC;
    out[1] = 0;
    x11_put16(out + 2, (unsigned)(padded / 4));
    x11_put32(out + 4, gc);
    x11_put32(out + 8, drawable);
    x11_put32(out + 12, valuemask);
    {
        int off = 16;
        if (valuemask & X11_GC_Foreground) { x11_put32(out + off, fg); off += 4; }
        if (valuemask & X11_GC_Background) { x11_put32(out + off, bg); off += 4; }
        if (valuemask & X11_GC_LineWidth) { x11_put32(out + off, linewidth); off += 4; }
    }
    return padded;
}

int x11_req_change_gc(unsigned char *out, int cap, uint32_t gc,
                      uint32_t valuemask, uint32_t value)
{
    int padded = (int)X11_PAD4(4 + 8 + 4);
    if (padded > cap)
        return -1;
    out[0] = X11_ChangeGC;
    out[1] = 0;
    x11_put16(out + 2, (unsigned)(padded / 4));
    x11_put32(out + 4, gc);
    x11_put32(out + 8, valuemask);
    x11_put32(out + 12, value);
    return padded;
}

int x11_req_clear_area(unsigned char *out, int cap, uint32_t wid, int exposures,
                       int x, int y, unsigned w, unsigned h)
{
    int padded = (int)X11_PAD4(4 + 12);
    if (padded > cap)
        return -1;
    out[0] = X11_ClearArea;
    out[1] = (unsigned char)(exposures ? 1 : 0);
    x11_put16(out + 2, (unsigned)(padded / 4));
    x11_put32(out + 4, wid);
    x11_put16(out + 8, (unsigned)x);
    x11_put16(out + 10, (unsigned)y);
    x11_put16(out + 12, w);
    x11_put16(out + 14, h);
    return padded;
}

int x11_req_poly_line(unsigned char *out, int cap, uint32_t drawable, uint32_t gc,
                      const short *pts, int npoints)
{
    int extra = 8 + npoints * 4, padded, i;

    if (npoints < 1)
        return -1;
    padded = (int)X11_PAD4(4 + extra);
    if (padded > cap)
        return -1;
    out[0] = X11_PolyLine;
    out[1] = X11_CoordModeOrigin;
    x11_put16(out + 2, (unsigned)(padded / 4));
    x11_put32(out + 4, drawable);
    x11_put32(out + 8, gc);
    for (i = 0; i < npoints; i++) {
        x11_put16(out + 12 + i * 4, (unsigned)(uint16_t)pts[i * 2]);
        x11_put16(out + 14 + i * 4, (unsigned)(uint16_t)pts[i * 2 + 1]);
    }
    return padded;
}

int x11_req_poly_rectangle(unsigned char *out, int cap, uint32_t drawable, uint32_t gc,
                           int fill, const short *rects, int nrects)
{
    int extra = 8 + nrects * 8, padded, i;

    if (nrects < 1)
        return -1;
    padded = (int)X11_PAD4(4 + extra);
    if (padded > cap)
        return -1;
    out[0] = (unsigned char)(fill ? X11_PolyFillRect : X11_PolyRectangle);
    out[1] = 0;
    x11_put16(out + 2, (unsigned)(padded / 4));
    x11_put32(out + 4, drawable);
    x11_put32(out + 8, gc);
    for (i = 0; i < nrects; i++) {
        x11_put16(out + 12 + i * 8, (unsigned)(uint16_t)rects[i * 4]);
        x11_put16(out + 14 + i * 8, (unsigned)(uint16_t)rects[i * 4 + 1]);
        x11_put16(out + 16 + i * 8, (unsigned)(uint16_t)rects[i * 4 + 2]);
        x11_put16(out + 18 + i * 8, (unsigned)(uint16_t)rects[i * 4 + 3]);
    }
    return padded;
}

int x11_req_image_text8(unsigned char *out, int cap, uint32_t drawable, uint32_t gc,
                        int x, int y, const char *s)
{
    return x11_req_image_text8_n(out, cap, drawable, gc, x, y, s,
                                s ? (int)strlen(s) : 0);
}

int x11_req_image_text8_n(unsigned char *out, int cap, uint32_t drawable, uint32_t gc,
                          int x, int y, const char *s, int n)
{
    int padded, i;

    if (!s || n < 1 || n > 255)
        return -1;
    padded = (int)X11_PAD4(4 + 12 + n);
    if (padded > cap)
        return -1;
    out[0] = X11_ImageText8;
    out[1] = (unsigned char)n;
    x11_put16(out + 2, (unsigned)(padded / 4));
    x11_put32(out + 4, drawable);
    x11_put32(out + 8, gc);
    x11_put16(out + 12, (unsigned)x);
    x11_put16(out + 14, (unsigned)y);
    memcpy(out + 16, s, (size_t)n);
    for (i = 16 + n; i < padded; i++)
        out[i] = 0;
    return padded;
}

int x11_req_query_pointer(unsigned char *out, int cap, uint32_t wid)
{
    int padded = hdr(out, cap, X11_QueryPointer, 0, 4);
    if (padded < 0)
        return -1;
    x11_put32(out + 4, wid);
    return padded;
}

int x11_req_get_input_focus(unsigned char *out, int cap)
{
    return hdr(out, cap, X11_GetInputFocus, 0, 0);
}

int x11_decode_event(const unsigned char *ev, int len, struct x11_event *out)
{
    if (!ev || len < X11_MAX_EVENT)
        return -1;
    memset(out, 0, sizeof *out);
    out->type = ev[0];
    out->seq = (unsigned short)x11_get16(ev + 2);
    switch (ev[0]) {
    case X11_EV_KeyPress:
    case X11_EV_ButtonPress:
        out->detail = ev[1];
        out->window = x11_get32(ev + 12);
        out->root = x11_get32(ev + 8);
        out->x = (int16_t)x11_get16(ev + 24);
        out->y = (int16_t)x11_get16(ev + 26);
        out->state = (unsigned short)x11_get16(ev + 28);
        if (ev[0] == X11_EV_KeyPress) {
            /* ASCII keysyms share the keycode for a plain ASCII keyboard in
             * most servers, but only keys with a printable keysym are useful
             * here: report the keycode so the app can decide. */
            out->keycode_mask = (unsigned char)((ev[1] >= 9 && ev[1] < 128) ? 1 : 0);
        }
        break;
    case X11_EV_Expose:
        out->window = x11_get32(ev + 4);
        out->x = (int16_t)x11_get16(ev + 8);
        out->y = (int16_t)x11_get16(ev + 10);
        out->width = (unsigned short)x11_get16(ev + 12);
        out->height = (unsigned short)x11_get16(ev + 14);
        out->count = (unsigned short)x11_get16(ev + 16);
        break;
    case X11_EV_ConfigureNotify:
        out->window = x11_get32(ev + 4);
        out->x = (int16_t)x11_get16(ev + 16);
        out->y = (int16_t)x11_get16(ev + 18);
        out->width = (unsigned short)x11_get16(ev + 20);
        out->height = (unsigned short)x11_get16(ev + 22);
        break;
    case 0:                             /* an X11 error packet */
        out->error_code = ev[1];
        out->major_opcode = ev[10];
        break;
    default:
        break;                          /* a type we do not model, still returned */
    }
    return (int)out->type;
}

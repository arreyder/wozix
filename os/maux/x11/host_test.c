/* host_test.c -- host unit tests for libx11-lite (A2-666).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -DX11_HOST -I os/maux/x11 \
 *       os/maux/x11/host_test.c os/maux/x11/x11_proto.c os/maux/x11/x11_client.c
 *
 * Every X11 request is checked byte for byte (opcode, length word, padding),
 * the setup reply parser is driven with a real-shaped reply, each core event
 * is decoded, and a **loopback mock X11 server** (forked) drives the whole
 * client: handshake, CreateWindow, an Expose redraw and a KeyPress exit.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "x11_proto.h"
#include "x11_client.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
    fflush(stdout);     /* a hang must still show how far the suite got */
}

static void test_display(void)
{
    char host[64];
    int disp = 0, port = 0;

    check(x11_parse_display("203.0.113.10:0", host, sizeof host, &disp, &port) &&
          strcmp(host, "203.0.113.10") == 0 && disp == 0 && port == 6000,
          "display: host:0 -> host and port 6000");
    check(x11_parse_display("lab:2", host, sizeof host, &disp, &port) &&
          disp == 2 && port == 6002, "display: host:2 -> port 6002");
    check(x11_parse_display(":1", host, sizeof host, &disp, &port) &&
          strcmp(host, "localhost") == 0 && port == 6001, "display: :1 -> localhost");
    check(x11_parse_display("h:0.1", host, sizeof host, &disp, &port) && port == 6000,
          "display: a screen suffix is accepted");
    check(!x11_parse_display("h", host, sizeof host, &disp, &port), "display: no colon is refused");
    check(!x11_parse_display("h:", host, sizeof host, &disp, &port), "display: no display number");
    check(!x11_parse_display("h:0x", host, sizeof host, &disp, &port), "display: junk is refused");
    check(!x11_parse_display("", host, sizeof host, &disp, &port), "display: empty is refused");
}

static void test_setup(void)
{
    unsigned char buf[128], cookie[8];
    struct x11_setup su;
    char err[64];
    int n;

    check(x11_auth_decode("0a0b0c", cookie, sizeof cookie) == 3 && cookie[1] == 0x0b,
          "auth: hex decodes");
    check(x11_auth_decode("0a0", cookie, sizeof cookie) < 0, "auth: an odd digit count is refused");
    check(x11_auth_decode("zz", cookie, sizeof cookie) < 0, "auth: non-hex is refused");

    n = x11_build_setup(0, 0, 0, buf, sizeof buf);
    check(n == 12, "setup: a no-auth request is 12 bytes");
    check(buf[0] == 0x6C && buf[2] == 11 && buf[3] == 0 && buf[4] == 0,
          "setup: byte order, major and minor");
    check(buf[6] == 0 && buf[7] == 0 && buf[8] == 0 && buf[9] == 0,
          "setup: no auth name or data length");
    n = x11_build_setup("MIT-MAGIC-COOKIE-1", (const unsigned char *)"\x01\x02\x03\x04",
                        4, buf, sizeof buf);
    check(n == 12 + 20 + 4, "setup: name and data are 4-byte padded");
    check(x11_get16(buf + 6) == 18 && x11_get16(buf + 8) == 4, "setup: the auth lengths");

    /* a real-shaped success reply, built here */
    {
        unsigned char rep[256];
        int off = 0, len = 0;
        memset(rep, 0, sizeof rep);
        rep[0] = 1;
        rep[2] = 11; rep[3] = 0;
        len = 8 + 88;
        x11_put16(rep + 6, 88 / 4);
        off = 8;
        x11_put32(rep + off, 11); off += 4;              /* release */
        x11_put32(rep + off, 0x00400000u); off += 4;     /* id base */
        x11_put32(rep + off, 0x003FFFFFu); off += 4;     /* id mask */
        x11_put32(rep + off, 0); off += 4;               /* motion buffer */
        x11_put16(rep + off, 0); off += 2;               /* vendor len */
        x11_put16(rep + off, 65535); off += 2;           /* max request */
        rep[off++] = 1;                                  /* screens */
        rep[off++] = 1;                                  /* formats */
        rep[off++] = 0; rep[off++] = 0; rep[off++] = 32; rep[off++] = 32;
        rep[off++] = 8; rep[off++] = 255;
        off += 4;                                        /* pad */
        rep[off++] = 24; rep[off++] = 32; rep[off++] = 32;
        off += 5;                                        /* pad */
        x11_put32(rep + off, 0x00000123u); off += 4;     /* root */
        x11_put32(rep + off, 0x00000020u); off += 4;     /* colormap */
        x11_put32(rep + off, 0x00FFFFFFu); off += 4;     /* white */
        x11_put32(rep + off, 0x00000000u); off += 4;     /* black */
        x11_put32(rep + off, 0); off += 4;               /* input masks */
        x11_put16(rep + off, 1024); off += 2;
        x11_put16(rep + off, 768); off += 2;
        x11_put16(rep + off, 300); off += 2;
        x11_put16(rep + off, 225); off += 2;
        x11_put16(rep + off, 1); off += 2;
        x11_put16(rep + off, 1); off += 2;
        x11_put32(rep + off, 0x00000123u); off += 4;     /* viewport root */
        rep[off++] = 0; rep[off++] = 0; rep[off++] = 24; rep[off++] = 0;
        {
            char msg[64];
            snprintf(msg, sizeof msg, "setup: the synthetic reply length (additional %d, total %d)", off, len);
            check(off == len - 8, msg);
        }
        check(x11_parse_setup(rep, len, &su, err, sizeof err) == 1, "setup: a success reply parses");
        check(su.id_base == 0x00400000u && su.id_mask == 0x003FFFFFu, "setup: id base and mask");
        check(su.root == 0x00000123u && su.white_pixel == 0x00FFFFFFu, "setup: root and white pixel");
        check(su.width_px == 1024 && su.height_px == 768 && su.root_depth == 24,
              "setup: the screen geometry and depth");
        check(su.nscreens == 1 && su.nformats == 1, "setup: screens and formats");
        rep[28] = 0;
        check(x11_parse_setup(rep, len, &su, err, sizeof err) == 0, "setup: no screens is refused");
        rep[28] = 1;
        rep[0] = 0;
        memcpy(rep + 8, "no xhost", 8);
        x11_put16(rep + 6, 2);
        check(x11_parse_setup(rep, 16, &su, err, sizeof err) == 0 &&
              strncmp(err, "no xhost", 8) == 0, "setup: a failure reply carries its reason");
        rep[0] = 1;
        check(x11_parse_setup(rep, 30, &su, err, sizeof err) == 0, "setup: a truncated reply is refused");
    }
}

static void test_requests(void)
{
    unsigned char buf[512];
    short pts[8], rects[8];
    int n;

    n = x11_req_create_window(buf, sizeof buf, 0x200001, 0x123, 10, 20, 320, 120, 1,
                              X11_CopyFromParent, 0, 0, 0);
    check(n == 32 && buf[0] == 1 && buf[1] == 0 && x11_get16(buf + 2) == 8, "req: CreateWindow header");
    check(x11_get32(buf + 4) == 0x200001 && x11_get32(buf + 8) == 0x123, "req: CreateWindow ids");
    check(x11_get16(buf + 12) == 10 && x11_get16(buf + 14) == 20 &&
          x11_get16(buf + 16) == 320 && x11_get16(buf + 18) == 120, "req: CreateWindow geometry");
    check(x11_get16(buf + 22) == X11_InputOutput, "req: CreateWindow class");
    check(n % 4 == 0, "req: CreateWindow is 4-byte aligned");
    check(x11_req_create_window(buf, 8, 1, 2, 0, 0, 1, 1, 0, 0, 0, 0, 0) < 0,
          "req: a short buffer is refused");
    /* A2-680: the request is exactly 8 + popcount(valuemask) words, and the
     * value list follows the 32 fixed bytes in bit order. The old builder
     * added the header twice and sent 9 words for a zero valuemask, which
     * real Xwayland rejects with BadLength (code 16, major opcode 1). */
    {
        uint32_t cw[2];
        cw[0] = 0x000000;                                    /* CWBackPixel */
        cw[1] = X11_EV_MASK_Exposure | X11_EV_MASK_KeyPress;  /* CWEventMask */
        n = x11_req_create_window(buf, sizeof buf, 0x200001, 0x123, 10, 20, 320, 120, 1,
                                  X11_CopyFromParent, 0,
                                  X11_CW_BackPixel | X11_CW_EventMask, cw);
        check(n == 40 && x11_get16(buf + 2) == 10, "req: CreateWindow with two values is 10 words");
        check(x11_get32(buf + 28) == (X11_CW_BackPixel | X11_CW_EventMask),
              "req: CreateWindow value mask");
        check(x11_get32(buf + 32) == 0x000000 && x11_get32(buf + 36) == 0x00008001,
              "req: CreateWindow value list");
        check(x11_req_create_window(buf, sizeof buf, 1, 2, 0, 0, 1, 1, 0, 0, 0,
                                    X11_CW_BackPixel, 0) < 0,
              "req: a value mask with no value list is refused");
    }

    /* ChangeProperty(WM_NAME): 24-byte header + the title padded to 4. The
     * data length is in format units, so the words must be 6 + padded/4 -- a
     * wrong count is a BadLength the way the CreateWindow mask was (A2-680),
     * and an unpadded short title is the classic off-by-one here (A2-683). */
    n = x11_req_set_wm_name(buf, sizeof buf, 0x200001, "Apple IIe - xhello", 19);
    check(n == 44 && x11_get16(buf + 2) == 11, "req: WM_NAME request is 11 words");
    check(buf[0] == X11_ChangeProperty && buf[1] == X11_PropModeReplace,
          "req: WM_NAME opcode and Replace mode");
    check(x11_get32(buf + 4) == 0x200001 && x11_get32(buf + 8) == 39 &&
          x11_get32(buf + 12) == 31,
          "req: WM_NAME window, WM_NAME atom 39, STRING atom 31");
    check(buf[16] == 8 && buf[17] == 0 && buf[18] == 0 && buf[19] == 0 &&
          x11_get32(buf + 20) == 19,
          "req: WM_NAME format 8 and 19 elements");
    check(memcmp(buf + 24, "Apple IIe - xhello", 19) == 0 && buf[43] == 0,
          "req: WM_NAME title, zero padded to a word");
    n = x11_req_set_wm_name(buf, sizeof buf, 7, "abc", 3);
    check(n == 28 && x11_get16(buf + 2) == 7 && x11_get32(buf + 20) == 3 && buf[27] == 0,
          "req: WM_NAME pads three bytes to one word");
    check(x11_req_set_wm_name(buf, 8, 7, "abc", 3) < 0 &&
          x11_req_set_wm_name(buf, sizeof buf, 7, 0, -1) < 0,
          "req: WM_NAME refuses a short buffer and a negative length");

    /* A2-1379: WM_NORMAL_HINTS pins the 80x24 terminal: 24-byte header + five
     * 32-bit words (flags, min_w, min_h, max_w, max_h) = 44 bytes / 11 words. */
    n = x11_req_set_wm_normal_hints(buf, sizeof buf, 0x200001, 640, 312);
    check(n == 44 && x11_get16(buf + 2) == 11,
          "req: WM_NORMAL_HINTS request is 11 words");
    check(buf[0] == X11_ChangeProperty && buf[1] == X11_PropModeReplace &&
          x11_get32(buf + 4) == 0x200001 && x11_get32(buf + 8) == 40 &&
          x11_get32(buf + 12) == 41,
          "req: WM_NORMAL_HINTS window and atoms 40/41");
    check(buf[16] == 32 && buf[17] == 0 && buf[18] == 0 && buf[19] == 0 &&
          x11_get32(buf + 20) == 5,
          "req: WM_NORMAL_HINTS format 32 and five elements");
    check(x11_get32(buf + 24) == (X11_HINT_PMinSize | X11_HINT_PMaxSize) &&
          x11_get32(buf + 28) == 640 && x11_get32(buf + 32) == 312 &&
          x11_get32(buf + 36) == 640 && x11_get32(buf + 40) == 312,
          "req: WM_NORMAL_HINTS flags and equal min/max");
    check(x11_req_set_wm_normal_hints(buf, 43, 7, 1, 1) < 0,
          "req: WM_NORMAL_HINTS refuses a short buffer");

    n = x11_req_map_window(buf, sizeof buf, 0x200001);
    check(n == 8 && buf[0] == 8 && x11_get16(buf + 2) == 2 && x11_get32(buf + 4) == 0x200001,
          "req: MapWindow");

    n = x11_req_create_gc(buf, sizeof buf, 0x200002, 0x200001,
                          X11_GC_Foreground | X11_GC_Background | X11_GC_LineWidth,
                          0xFFFFFF, 0, 1);
    check(n == 28 && buf[0] == 55 && x11_get16(buf + 2) == 7, "req: CreateGC with three values");
    check(x11_get32(buf + 12) == (X11_GC_Foreground | X11_GC_Background | X11_GC_LineWidth),
          "req: CreateGC value mask");
    n = x11_req_create_gc(buf, sizeof buf, 1, 2, 0, 0, 0, 0);
    check(n == 16 && x11_get16(buf + 2) == 4, "req: CreateGC with no values");

    n = x11_req_change_gc(buf, sizeof buf, 0x200002, X11_GC_Foreground, 0x00FF00);
    check(n == 16 && buf[0] == 56 && x11_get32(buf + 12) == 0x00FF00, "req: ChangeGC");

    n = x11_req_clear_area(buf, sizeof buf, 0x200001, 1, 0, 0, 320, 120);
    check(n == 16 && buf[0] == 61 && buf[1] == 1 && x11_get16(buf + 12) == 320,
          "req: ClearArea with exposures");

    pts[0] = 4; pts[1] = 30; pts[2] = 310; pts[3] = 30;
    n = x11_req_poly_line(buf, sizeof buf, 0x200001, 0x200002, pts, 2);
    check(n == 20 && buf[0] == 65 && buf[1] == X11_CoordModeOrigin && x11_get16(buf + 2) == 5,
          "req: PolyLine");
    check(x11_get16(buf + 12) == 4 && x11_get16(buf + 16) == 310 && x11_get16(buf + 18) == 30,
          "req: PolyLine points");

    rects[0] = 2; rects[1] = 2; rects[2] = 315; rects[3] = 115;
    n = x11_req_poly_rectangle(buf, sizeof buf, 0x200001, 0x200002, 0, rects, 1);
    check(n == 20 && buf[0] == 67, "req: PolyRectangle");
    n = x11_req_poly_rectangle(buf, sizeof buf, 0x200001, 0x200002, 1, rects, 1);
    check(n == 20 && buf[0] == 70, "req: PolyFillRectangle");

    n = x11_req_image_text8(buf, sizeof buf, 0x200001, 0x200002, 12, 60, "Hello");
    check(n == 24 && buf[0] == 76 && buf[1] == 5 && x11_get16(buf + 2) == 6,
          "req: ImageText8 length and padding");
    check(memcmp(buf + 16, "Hello", 5) == 0 && buf[21] == 0, "req: ImageText8 string and pad");
    n = x11_req_image_text8(buf, sizeof buf, 1, 2, 3, 4, "abcdefgh");
    check(n == 24 && x11_get16(buf + 2) == 6,
          "req: an 8-byte ImageText8 is already a multiple of 4");

    n = x11_req_query_pointer(buf, sizeof buf, 0x200001);
    check(n == 8 && buf[0] == 38, "req: QueryPointer");
    n = x11_req_get_input_focus(buf, sizeof buf);
    check(n == 4 && buf[0] == 43 && x11_get16(buf + 2) == 1, "req: GetInputFocus");
}

static void test_events(void)
{
    unsigned char ev[32];
    struct x11_event e;

    memset(ev, 0, sizeof ev);
    ev[0] = X11_EV_Expose;
    x11_put16(ev + 2, 7);
    x11_put32(ev + 4, 0x200001);
    x11_put16(ev + 8, 5);
    x11_put16(ev + 10, 6);
    x11_put16(ev + 12, 100);
    x11_put16(ev + 14, 50);
    x11_put16(ev + 16, 1);
    check(x11_decode_event(ev, 32, &e) == X11_EV_Expose, "event: Expose decodes");
    check(e.window == 0x200001 && e.x == 5 && e.y == 6 && e.width == 100 &&
          e.height == 50 && e.count == 1, "event: Expose fields");

    memset(ev, 0, sizeof ev);
    ev[0] = X11_EV_KeyPress;
    ev[1] = 0x18;                       /* the keycode for 'q' on most layouts */
    x11_put32(ev + 12, 0x200001);
    x11_put16(ev + 24, 12);
    x11_put16(ev + 26, 34);
    x11_put16(ev + 28, 0x01);
    check(x11_decode_event(ev, 32, &e) == X11_EV_KeyPress, "event: KeyPress decodes");
    check(e.detail == 0x18 && e.window == 0x200001 && e.x == 12 && e.y == 34 && e.state == 1,
          "event: KeyPress fields");

    memset(ev, 0, sizeof ev);
    ev[0] = X11_EV_ButtonPress;
    ev[1] = 1;
    x11_put32(ev + 12, 0x200001);
    check(x11_decode_event(ev, 32, &e) == X11_EV_ButtonPress && e.detail == 1,
          "event: ButtonPress decodes");

    memset(ev, 0, sizeof ev);
    ev[0] = X11_EV_ConfigureNotify;
    x11_put32(ev + 4, 0x200001);
    x11_put16(ev + 20, 640);
    x11_put16(ev + 22, 480);
    check(x11_decode_event(ev, 32, &e) == X11_EV_ConfigureNotify &&
          e.width == 640 && e.height == 480, "event: ConfigureNotify decodes");

    memset(ev, 0, sizeof ev);
    ev[0] = 0;                          /* an X11 error packet */
    ev[1] = 0x0A;                       /* BadAlloc */
    ev[10] = 0x2A;                      /* major opcode: CreateGC */
    check(x11_decode_event(ev, 32, &e) == 0, "event: an error packet decodes as type 0");
    check(e.error_code == 0x0A && e.major_opcode == 0x2A,
          "event: the error code and major opcode are reported");

    check(x11_decode_event(ev, 16, &e) < 0, "event: a short buffer is refused");
}

/* ---- the loopback mock X11 server ---- */
/* Build the success reply. `pad` appends that many extra bytes after Screen 0
 * (a stand-in for the GLX visuals a real server sends): the Screen 0 fields
 * still live in the 512-byte prefix, so the client must drain the tail. */
static void build_reply(unsigned char *rep, int cap, int *lenp, int pad)
{
    int off = 8;
    memset(rep, 0, (size_t)cap);
    rep[0] = 1;
    rep[2] = 11;
    x11_put32(rep + off, 11); off += 4;
    x11_put32(rep + off, 0x00400000u); off += 4;
    x11_put32(rep + off, 0x003FFFFFu); off += 4;
    off += 4;                                       /* motion */
    off += 2;                                       /* vendor len */
    x11_put16(rep + off, 65535); off += 2;
    rep[off++] = 1; rep[off++] = 1;
    rep[off++] = 0; rep[off++] = 0; rep[off++] = 32; rep[off++] = 32;
    rep[off++] = 8; rep[off++] = 255;
    off += 4;
    rep[off++] = 24; rep[off++] = 32; rep[off++] = 32;
    off += 5;
    x11_put32(rep + off, 0x123); off += 4;
    off += 4;                                       /* colormap */
    x11_put32(rep + off, 0xFFFFFF); off += 4;
    off += 4;                                       /* black */
    off += 4;                                       /* input masks */
    x11_put16(rep + off, 1024); off += 2;
    x11_put16(rep + off, 768); off += 2;
    x11_put16(rep + off, 300); off += 2;
    x11_put16(rep + off, 225); off += 2;
    x11_put16(rep + off, 1); off += 2;
    x11_put16(rep + off, 1); off += 2;
    off += 4;                                       /* viewport */
    rep[off++] = 0; rep[off++] = 0; rep[off++] = 24; rep[off++] = 0;
    /* off is 96: the 8-byte prefix plus 88 bytes of additional data (40 header
     * fields + 8-byte FORMAT + 40-byte screen), verified field by field in
     * test_setup(). `pad` then extends the tail, as a real server does. */
    if (pad > 0)
        memset(rep + off, 0, (size_t)pad);
    x11_put16(rep + 6, (unsigned)((off - 8 + pad) / 4));
    *lenp = off + pad;
}

static int read_full(int fd, unsigned char *b, int n)
{
    int got = 0;
    while (got < n) {
        ssize_t r = read(fd, b + got, (size_t)(n - got));
        if (r <= 0)
            return got;
        got += (int)r;
    }
    return got;
}

static void mock_server(int listenfd, int *status, int pad)
{
    int fd = accept(listenfd, 0, 0);
    unsigned char buf[1024], rep[4096 + 64];
    int reply_len, n;

    *status = 1;
    if (fd < 0)
        return;
    /* the setup request: 12 bytes, byte order 'l', major 11 */
    if (read_full(fd, buf, 12) != 12 || buf[0] != 0x6C || buf[2] != 11) {
        *status = 2;
        close(fd);
        return;
    }
    build_reply(rep, (int)sizeof rep, &reply_len, pad);
    if (write(fd, rep, (size_t)reply_len) != reply_len) {
        *status = 3;
        close(fd);
        return;
    }
    /* CreateWindow: op 1, then exactly 8 + popcount(valuemask) words. The
     * server validates the count the way a real X server does: a mismatch is
     * a protocol error (BadLength, code 16, major opcode 1), not a hang. */
    if (read_full(fd, buf, 32) != 32 || buf[0] != X11_CreateWindow) {
        *status = 4;
        close(fd);
        return;
    }
    {
        int words = (int)x11_get16(buf + 2);
        uint32_t vm = x11_get32(buf + 28);
        int want = 8, i;
        for (i = 0; i < 32; i++)
            if (vm & ((uint32_t)1 << i))
                want++;
        if (words != want) {
            unsigned char errp[32];
            ssize_t w;
            memset(errp, 0, sizeof errp);
            errp[0] = 0;                 /* an X11 error packet */
            errp[1] = 16;                /* BadLength */
            errp[10] = X11_CreateWindow; /* major opcode */
            w = write(fd, errp, 32);
            (void)w;
            *status = 4;
            close(fd);
            return;
        }
        if (words > 8 && read_full(fd, buf + 32, (words - 8) * 4) != (words - 8) * 4) {
            *status = 4;
            close(fd);
            return;
        }
    }
    /* ChangeProperty(WM_NAME): op 18, a 24-byte header then the title padded
     * to a 4-byte boundary. The server validates the word count the way a
     * real one does -- a mismatch is BadLength with major opcode 18, so a
     * window manager never has to see a malformed request (A2-683). */
    if (read_full(fd, buf, 24) != 24 || buf[0] != X11_ChangeProperty) {
        *status = 4;
        close(fd);
        return;
    }
    {
        int words = (int)x11_get16(buf + 2);
        uint32_t len = x11_get32(buf + 20);
        int padded = (int)((len + 3u) & ~3u);
        if (words != 6 + padded / 4 || buf[1] != X11_PropModeReplace ||
            x11_get32(buf + 8) != 39 || x11_get32(buf + 12) != 31 ||
            buf[16] != 8 || buf[17] != 0 || buf[18] != 0 || buf[19] != 0) {
            unsigned char errp[32];
            memset(errp, 0, sizeof errp);
            errp[1] = 16;                      /* BadLength */
            errp[10] = X11_ChangeProperty;     /* major opcode */
            if (write(fd, errp, 32) < 0) { /* the client sees the error */ }
            *status = 4;
            close(fd);
            return;
        }
        if (padded > 0 && read_full(fd, buf, padded) != padded) {
            *status = 4;
            close(fd);
            return;
        }
        if (memcmp(buf, "Apple IIe - xhello", 19) != 0 || buf[19] != 0) {
            *status = 4;
            close(fd);
            return;
        }
    }
    *status = 5;                        /* exactly what the client sent */
    /* an Expose then a KeyPress */
    {
        unsigned char ev[32];
        memset(ev, 0, sizeof ev);
        ev[0] = X11_EV_Expose;
        x11_put32(ev + 4, x11_get32(buf + 4));
        x11_put16(ev + 12, 320);
        x11_put16(ev + 14, 120);
        if (write(fd, ev, 32) != 32) {
            *status = 6;
            close(fd);
            return;
        }
        memset(ev, 0, sizeof ev);
        ev[0] = X11_EV_KeyPress;
        ev[1] = 0x18;
        x11_put32(ev + 12, x11_get32(buf + 4));
        if (write(fd, ev, 32) != 32) {
            *status = 7;
            close(fd);
            return;
        }
    }
    /* drain anything else (CreateGC/MapWindow/ClearArea/redraw) */
    while ((n = (int)read(fd, buf, sizeof buf)) > 0)
        ;
    close(fd);
    *status = 8;
}

static void check_tag(int cond, const char *tag, const char *what)
{
    char msg[192];
    snprintf(msg, sizeof msg, "%s: %s", tag, what);
    check(cond, msg);
}

/* Drive the whole client against a mock server whose setup reply is 96 bytes
 * plus `pad` (pad = 4000 makes a 4 KiB reply like a real Xwayland server). */
static void test_e2e(int pad, const char *tag)
{
    int lfd, status = 0;
    pid_t pid;
    struct sockaddr_in sa;
    struct x11_conn c;
    struct x11_event ev;
    unsigned char req[600];
    char display[64], err[128];
    int n, i, disp, saw_expose = 0, saw_key = 0;

    lfd = socket(AF_INET, SOCK_STREAM, 0);
    check_tag(lfd >= 0, tag, "the mock server socket");
    /* Port 6000 + display is the protocol's own rule, so the test uses it too:
     * scan a few display numbers for a free one. */
    for (disp = 20; disp < 80; disp++) {
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port = htons((unsigned short)(6000 + disp));
        if (bind(lfd, (struct sockaddr *)&sa, sizeof sa) == 0)
            break;
    }
    if (disp == 80 || listen(lfd, 1) != 0) {
        check_tag(0, tag, "no free display port for the mock server");
        return;
    }
    snprintf(display, sizeof display, "127.0.0.1:%d", disp);
    pid = fork();
    if (pid == 0) {
        mock_server(lfd, &status, pad); /* the child runs the server */
        _exit(status);                  /* fork does not share memory: exit code */
    }
    {
        int rc = x11_connect(&c, display, 0, 0, 0, err, sizeof err);
        char msg[320];
        snprintf(msg, sizeof msg, "the handshake succeeds (%s: %s)", display, rc ? err : "ok");
        check_tag(rc == 0, tag, msg);
    }
    check_tag(c.setup.id_base == 0x00400000u && c.setup.root == 0x123u, tag, "setup fields");
    check_tag(c.screen_w == 1024 && c.screen_h == 768, tag, "the screen geometry");
    {
        /* A 16-bit `unsigned` return truncated 0x00400000 to 0x0000 on the
         * 6502 (A2-678); on the host the value check still pins the contract. */
        uint32_t id0 = x11_new_id(&c);
        uint32_t id1 = x11_new_id(&c);
        check_tag(id0 == 0x00400000u && id1 == 0x00400008u, tag,
                  "x11_new_id preserves the 32-bit id_base (upper 16 bits set)");
    }

    {
        uint32_t cw[2];
        uint32_t wid = x11_new_id(&c);
        cw[0] = c.setup.black_pixel;                          /* CWBackPixel */
        cw[1] = X11_EV_MASK_Exposure | X11_EV_MASK_KeyPress;  /* CWEventMask */
        n = x11_req_create_window(req, sizeof req, wid, c.setup.root, 10, 10,
                                  320, 120, 1, X11_CopyFromParent, 0,
                                  X11_CW_BackPixel | X11_CW_EventMask, cw);
        check_tag(n == 40 && x11_send_buf(&c, req, n) == 40, tag, "CreateWindow is sent");
        n = x11_req_set_wm_name(req, sizeof req, wid, "Apple IIe - xhello", 19);
        check_tag(n == 44 && x11_send_buf(&c, req, n) == n, tag,
                  "ChangeProperty(WM_NAME) is sent and the mock server accepts it");
    }

    for (i = 0; i < 2; i++) {
        int r = x11_read_event(&c, &ev, 1000);
        if (r == 1 && ev.type == X11_EV_Expose) {
            saw_expose = 1;
            /* a real client would redraw here; prove the path works */
            n = x11_req_image_text8(req, sizeof req, 0x200001, 0x200002, 12, 60, "Hello");
            (void)x11_send_buf(&c, req, n);
        } else if (r == 1 && ev.type == X11_EV_KeyPress) {
            saw_key = 1;
        }
    }
    check_tag(saw_expose, tag, "the client received Expose");
    check_tag(saw_key, tag, "the client received KeyPress");
    {
        /* A2-1418: a 0 timeout means "try once, do not wait" -- an idle
         * client must return 0, not block (the target arm pumps the
         * frame transport's credit window with one status exchange
         * first, then reads only when data waits). */
        int r = x11_read_event(&c, &ev, 0);
        check_tag(r == 0, tag, "x11_read_event(timeout=0) returns 0 when idle");
    }
    x11_close(&c);
    close(lfd);
    {
        int wstat = 0;
        waitpid(pid, &wstat, 0);
        check_tag(WIFEXITED(wstat) && WEXITSTATUS(wstat) == 8, tag,
                  "the mock server saw the whole exchange");
    }
}

/* A2-894: a dashboard frame packs its requests into one buffer and sends it
 * with exactly one transport write. The pipe stands in for the gateway
 * socket: it is a real fd, so tcp_write() writes real bytes. */
static void test_batch(void)
{
    const char *tag = "batch";
    unsigned char req[300], frame[1024], sink[1024];
    struct x11_batch b;
    struct x11_conn c;
    short rect[4], pts[4];
    char line[32];
    int n, i, off = 0, seen = 0, pipefd[2], got;

    x11_batch_init(&b, frame, (int)sizeof frame);
    check_tag(x11_batch_add(&b, req, 0) == -1, tag, "a zero-length request is refused");

    rect[0] = 0; rect[1] = 0; rect[2] = 319; rect[3] = 119;
    n = x11_req_poly_rectangle(req, sizeof req, 0x200001, 0x200002, 0, rect, 1);
    check_tag(n > 0 && x11_batch_add(&b, req, n) == 0, tag, "batch: PolyRectangle");
    for (i = 0; i < 5; i++) {
        snprintf(line, sizeof line, "maux xsysmon line %d", i);
        n = x11_req_image_text8(req, sizeof req, 0x200001, 0x200002, 8, 16 + i * 18, line);
        check_tag(n > 0 && x11_batch_add(&b, req, n) == 0, tag, "batch: ImageText8");
    }
    pts[0] = 0; pts[1] = 0; pts[2] = 319; pts[3] = 100;
    n = x11_req_poly_line(req, sizeof req, 0x200001, 0x200002, pts, 2);
    check_tag(n > 0 && x11_batch_add(&b, req, n) == 0, tag, "batch: PolyLine");
    check_tag(b.count == 7 && b.len > 0 && b.len % 4 == 0, tag,
              "one frame holds the 7 requests");
    while (off < b.len) {
        int rlen = 4 * (int)x11_get16(frame + off + 2);
        if (rlen < 4 || off + rlen > b.len)
            break;
        off += rlen;
        seen++;
    }
    check_tag(off == b.len && seen == 7, tag, "the frame walks as 7 framed requests");
    check_tag(x11_batch_add(&b, req, (int)sizeof frame) == -1, tag,
              "an over-long frame is refused");

    if (pipe(pipefd) != 0) {
        check_tag(0, tag, "pipe()");
        return;
    }
    memset(&c, 0, sizeof c);
    c.fd = pipefd[1];
    c.connected = 1;
    x11_write_calls = 0;
    check_tag(x11_batch_send(&c, &b) == b.len && x11_write_calls == 1, tag,
              "the whole frame is exactly one transport write");
    got = (int)read(pipefd[0], sink, sizeof sink);
    check_tag(got == b.len && memcmp(sink, frame, (size_t)b.len) == 0, tag,
              "the bytes on the wire are the packed frame");
    close(pipefd[0]);
    close(pipefd[1]);
}

int main(void)
{
    test_display();
    test_batch();
    test_setup();
    test_requests();
    test_events();
    test_e2e(0, "e2e");
    test_e2e(4000, "e2e 4 KiB setup reply");
    printf("x11_lite: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

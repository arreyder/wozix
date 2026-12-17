/* xhello -- open a remote X11 window and draw into it (A2-666).
 *
 *   xhello [-d <DISPLAY>] [-auth <hex cookie>] [-n <events>]
 *
 * DISPLAY (or -d) is "host:display[.screen]"; the cookie is the MIT-MAGIC-COOKIE-1
 * hex key (or XAUTH_COOKIE). It draws a border and a greeting, redraws on
 * Expose, and exits on a key press (or after -n events). 0 kernel bytes: the
 * whole X11 client is the userland libx11-lite.
 */

#include "cli_help.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../os/maux/x11/x11_client.h"

#define WIN_W 320
#define XHELLO_WM_NAME "Apple IIe - xhello"
#define WIN_H 120

static void redraw(struct x11_conn *c, uint32_t win, uint32_t gc)
{
    unsigned char req[600];
    short rect[4], line[4];
    int n;

    rect[0] = 0; rect[1] = 0; rect[2] = WIN_W - 1; rect[3] = WIN_H - 1;
    n = x11_req_poly_rectangle(req, sizeof req, win, gc, 0, rect, 1);
    (void)x11_send_buf(c, req, n);

    rect[0] = 2; rect[1] = 2; rect[2] = WIN_W - 5; rect[3] = WIN_H - 5;
    n = x11_req_poly_rectangle(req, sizeof req, win, gc, 0, rect, 1);
    (void)x11_send_buf(c, req, n);

    line[0] = 4; line[1] = 30; line[2] = WIN_W - 6; line[3] = 30;
    n = x11_req_poly_line(req, sizeof req, win, gc, line, 2);
    (void)x11_send_buf(c, req, n);

    n = x11_req_image_text8(req, sizeof req, win, gc, 12, 60,
                            "Hello from Apple IIe (Wozix)!");
    (void)x11_send_buf(c, req, n);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: xhello [-d DISPLAY] [-auth <hex cookie>] [-n events]\n");
        return 0;
    }
    struct x11_conn c;
    const char *display = 0, *authhex = 0;
    unsigned char cookie[16];
    int cookie_len = 0, max_events = -1, i, seen = 0;
    uint32_t win, gc, cw[2];
    unsigned char req[600];
    char err[128];
    int n;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc)
            display = argv[++i];
        else if (strcmp(argv[i], "-auth") == 0 && i + 1 < argc)
            authhex = argv[++i];
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            max_events = atoi(argv[++i]);
        else {
            fprintf(stderr, "usage: xhello [-d DISPLAY] [-auth <hex cookie>] [-n events]\n");
            return 2;
        }
    }
    if (!display)
        display = getenv("DISPLAY");
    if (!display)
        display = ":0";
    if (!authhex)
        authhex = getenv("XAUTH_COOKIE");
    if (authhex && (cookie_len = x11_auth_decode(authhex, cookie, sizeof cookie)) < 0) {
        fprintf(stderr, "xhello: -auth must be hex bytes\n");
        return 2;
    }
    printf("XHELLO connecting %s...\n", display);
    if (x11_connect(&c, display, cookie_len ? "MIT-MAGIC-COOKIE-1" : 0,
                    cookie, cookie_len, err, sizeof err) != 0) {
        fprintf(stderr, "xhello: %s\n", err);
        return 1;
    }
    printf("XHELLO connected %s root=%08lx %ux%u depth %u\n", display,
           (unsigned long)c.setup.root, c.screen_w, c.screen_h, c.setup.root_depth);

    win = x11_new_id(&c);
    gc = x11_new_id(&c);
    /* Paint the background and ask for Expose + KeyPress: a valuemask of 0
     * leaves the window undefined and delivers nothing (A2-680). */
    cw[0] = c.setup.black_pixel;                          /* CWBackPixel */
    cw[1] = X11_EV_MASK_Exposure | X11_EV_MASK_KeyPress;  /* CWEventMask */
    n = x11_req_create_window(req, sizeof req, win, c.setup.root, 10, 10,
                              WIN_W, WIN_H, 1, X11_CopyFromParent, 0,
                              X11_CW_BackPixel | X11_CW_EventMask, cw);
    if (n < 0 || x11_send_buf(&c, req, n) < 0) {
        fprintf(stderr, "xhello: CreateWindow failed\n");
        return 1;
    }
    /* Name the window: without WM_NAME the taskbar shows "(has no name)". */
    n = x11_req_set_wm_name(req, sizeof req, win, XHELLO_WM_NAME,
                            (int)(sizeof XHELLO_WM_NAME - 1));
    if (n < 0 || x11_send_buf(&c, req, n) < 0) {
        fprintf(stderr, "xhello: ChangeProperty(WM_NAME) failed\n");
        return 1;
    }
    n = x11_req_create_gc(req, sizeof req, gc, win,
                          X11_GC_Foreground | X11_GC_Background | X11_GC_LineWidth,
                          c.setup.white_pixel, c.setup.black_pixel, 1);
    if (n < 0 || x11_send_buf(&c, req, n) < 0) {
        fprintf(stderr, "xhello: CreateGC failed\n");
        return 1;
    }
    n = x11_req_map_window(req, sizeof req, win);
    (void)x11_send_buf(&c, req, n);
    n = x11_req_clear_area(req, sizeof req, win, 1, 0, 0, WIN_W, WIN_H);
    (void)x11_send_buf(&c, req, n);
    printf("XHELLO mapped win=%08lx\n", (unsigned long)win);

    for (;;) {
        struct x11_event ev;
        int r = x11_read_event(&c, &ev, 5000);
        if (r <= 0)
            break;
        seen++;
        if (ev.type == X11_EV_Expose) {
            redraw(&c, win, gc);
        } else if (ev.type == X11_EV_KeyPress) {
            printf("XHELLO key %u -> closing\n", (unsigned)ev.detail);
            break;
        } else if (ev.type == 0) {
            fprintf(stderr, "XHELLO X11 error code=%u major=%u\n",
                    (unsigned)ev.error_code, (unsigned)ev.major_opcode);
        }
        if (max_events > 0 && seen >= max_events)
            break;
    }
    x11_close(&c);
    printf("XHELLO OK %d events\n", seen);
    return 0;
}

/* xsysmon -- a remote X11 dashboard of the maux system counters (A2-666).
 *
 *   xsysmon [-d <DISPLAY>] [-n <frames>]
 *
 * Opens a 400x180 window and, once a second, asks the kernel for SYS_KSTAT and
 * draws uptime, RamWorks banks, syscalls/s, disk and pipe rates as text plus a
 * PolyLine sparkline of the syscall rate. Expose redraws; a key press exits.
 * The metrics are the same ones sysmon(1)/iotop(1) show; the display is remote.
 */

#include "cli_help.h"
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../os/maux/x11/x11_client.h"
#include "xsysmon_pad.h"

#define WIN_W 400
#define XSYSMON_WM_NAME "Apple IIe - xsysmon"
#define WIN_H 180
#define SPARK 64

static unsigned long ticks(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) == 0 ? t.ticks : 0;
}

/* Report an X11 error packet (type 0) instead of dropping it silently. */
static int note_error(const struct x11_event *ev)
{
    if (ev->type == 0) {
        fprintf(stderr, "XSYSMON X11 error code=%u major=%u\n",
                (unsigned)ev->error_code, (unsigned)ev->major_opcode);
        return 1;
    }
    return 0;
}

static void text_add(struct x11_batch *b, uint32_t win, uint32_t gc, int x, int y, const char *s)
{
    unsigned char req[300];
    int n = x11_req_image_text8(req, sizeof req, win, gc, x, y, s);
    if (n > 0)
        (void)x11_batch_add(b, req, n);
}

struct rates {
    unsigned long syscalls, switches, mli_reads, mli_writes, pipe_reads, pipe_writes;
};

/* A2-894: the frame is one write. The old draw() sent 7 requests (the
 * PolyRectangle, 5 ImageText8 lines and the PolyLine) as 7 separate
 * x11_send_buf() calls, so over --netgw a frame cost 7 round-trips; they are
 * packed into one buffer here and sent once. The buffer is static: a 1 KB
 * frame does not belong on the maux stack. */
static unsigned char frame_buf[1024];

static void draw(struct x11_conn *c, uint32_t win, uint32_t gc,
                 const struct maux_kstat_sys *k, const struct rates *r,
                 const short *spark, int nspark)
{
    char line[64];
    unsigned char req[600];
    struct x11_batch b;
    short rect[4];
    int n, i;

    x11_batch_init(&b, frame_buf, (int)sizeof frame_buf);

    rect[0] = 0; rect[1] = 0; rect[2] = WIN_W - 1; rect[3] = WIN_H - 1;
    n = x11_req_poly_rectangle(req, sizeof req, win, gc, 0, rect, 1);
    if (n > 0)
        (void)x11_batch_add(&b, req, n);

    snprintf(line, sizeof line, "Wozix xsysmon  uptime %lus", k->ticks / 60UL);
    text_add(&b, win, gc, 8, 16, line);
    snprintf(line, sizeof line, "RamWorks banks  %u used  %u free",
             (unsigned)(k->banks_total - k->banks_free), (unsigned)k->banks_free);
    text_add(&b, win, gc, 8, 34, line);
    snprintf(line, sizeof line, "syscalls %lu/s   switches %lu/s",
             r->syscalls, r->switches);
    xsysmon_pad_rate(line, sizeof line);
    text_add(&b, win, gc, 8, 52, line);
    snprintf(line, sizeof line, "disk r/w %lu/%lu   pipe r/w %lu/%lu",
             r->mli_reads, r->mli_writes, r->pipe_reads, r->pipe_writes);
    xsysmon_pad_rate(line, sizeof line);
    text_add(&b, win, gc, 8, 70, line);
    snprintf(line, sizeof line, "pool %u/%u free   OFT %u/%u",
             (unsigned)k->pool_free, (unsigned)k->pool_total,
             (unsigned)k->oft_used, (unsigned)k->oft_max);
    text_add(&b, win, gc, 8, 88, line);

    /* the sparkline: a PolyLine across the width */
    n = x11_req_poly_line(req, sizeof req, win, gc, spark, nspark);
    if (n > 0)
        (void)x11_batch_add(&b, req, n);

    (void)x11_batch_send(c, &b);        /* the whole frame, one round-trip */
    for (i = 0; i < 1; i++)
        (void)i;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: xsysmon [-d DISPLAY] [-n frames]\n");
        return 0;
    }
    struct x11_conn c;
    struct maux_kstat_sys prev, cur;
    const char *display = 0;
    uint32_t win, gc, cw[2];
    unsigned char req[600];
    char err[128];
    short spark[SPARK * 2];
    int max_frames = -1, frame = 0, i, n, have_prev = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc)
            display = argv[++i];
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            max_frames = atoi(argv[++i]);
        else {
            fprintf(stderr, "usage: xsysmon [-d DISPLAY] [-n frames]\n");
            return 2;
        }
    }
    if (!display)
        display = getenv("DISPLAY");
    if (!display)
        display = ":0";
    if (maux_kstat_sys(&prev) != 0) {
        fprintf(stderr, "xsysmon: SYS_KSTAT unavailable\n");
        return 1;
    }
    printf("XSYSMON connecting %s...\n", display);
    if (x11_connect(&c, display, 0, 0, 0, err, sizeof err) != 0) {
        fprintf(stderr, "xsysmon: %s\n", err);
        return 1;
    }
    win = x11_new_id(&c);
    gc = x11_new_id(&c);
    /* Paint the background and ask for Expose + KeyPress: a valuemask of 0
     * leaves the window undefined and delivers nothing (A2-680). */
    cw[0] = c.setup.black_pixel;                          /* CWBackPixel */
    cw[1] = X11_EV_MASK_Exposure | X11_EV_MASK_KeyPress;  /* CWEventMask */
    n = x11_req_create_window(req, sizeof req, win, c.setup.root, 20, 20,
                              WIN_W, WIN_H, 1, X11_CopyFromParent, 0,
                              X11_CW_BackPixel | X11_CW_EventMask, cw);
    if (n < 0 || x11_send_buf(&c, req, n) < 0) {
        fprintf(stderr, "xsysmon: CreateWindow failed\n");
        return 1;
    }
    /* Name the window: without WM_NAME the taskbar shows "(has no name)". */
    n = x11_req_set_wm_name(req, sizeof req, win, XSYSMON_WM_NAME,
                            (int)(sizeof XSYSMON_WM_NAME - 1));
    if (n < 0 || x11_send_buf(&c, req, n) < 0) {
        fprintf(stderr, "xsysmon: ChangeProperty(WM_NAME) failed\n");
        return 1;
    }
    n = x11_req_create_gc(req, sizeof req, gc, win,
                          X11_GC_Foreground | X11_GC_Background | X11_GC_LineWidth,
                          c.setup.white_pixel, c.setup.black_pixel, 1);
    (void)x11_send_buf(&c, req, n);
    n = x11_req_map_window(req, sizeof req, win);
    (void)x11_send_buf(&c, req, n);
    printf("XSYSMON mapped win=%08lx\n", (unsigned long)win);

    for (i = 0; i < SPARK; i++) {
        spark[i * 2] = (short)(8 + i * (WIN_W - 16) / SPARK);
        spark[i * 2 + 1] = (short)(WIN_H - 24);
    }

    for (;;) {
        unsigned long t0 = ticks(), t1;
        unsigned long dsys;
        struct rates rates;
        struct x11_event ev;
        int r;

        if (maux_kstat_sys(&cur) != 0)
            break;
        dsys = have_prev && cur.syscalls >= prev.syscalls ? cur.syscalls - prev.syscalls : 0;
        memset(&rates, 0, sizeof rates);
        if (have_prev) {
            rates.syscalls = cur.syscalls >= prev.syscalls ? cur.syscalls - prev.syscalls : 0;
            rates.switches = cur.switches >= prev.switches ? cur.switches - prev.switches : 0;
            rates.mli_reads = cur.mli_reads >= prev.mli_reads ? cur.mli_reads - prev.mli_reads : 0;
            rates.mli_writes = cur.mli_writes >= prev.mli_writes ? cur.mli_writes - prev.mli_writes : 0;
            rates.pipe_reads = cur.pipe_reads >= prev.pipe_reads ? cur.pipe_reads - prev.pipe_reads : 0;
            rates.pipe_writes = cur.pipe_writes >= prev.pipe_writes ? cur.pipe_writes - prev.pipe_writes : 0;
        }
        /* shift the sparkline and push the newest syscall rate */
        for (i = 0; i < SPARK - 1; i++)
            spark[i * 2 + 1] = spark[(i + 1) * 2 + 1];
        { unsigned long rate = dsys > 100 ? 100 : dsys;
          spark[(SPARK - 1) * 2 + 1] = (short)(WIN_H - 24 - (int)(rate * (WIN_H - 60) / 100)); }
        draw(&c, win, gc, &cur, &rates, spark, SPARK);
        prev = cur;
        have_prev = 1;

        r = x11_read_event(&c, &ev, 0);
        if (r > 0 && (note_error(&ev) || ev.type == X11_EV_KeyPress))
            break;
        if (r < 0)
            break;
        if (max_frames > 0 && ++frame >= max_frames)
            break;

        /* pace to one frame a second with the 60 Hz tick */
        t1 = ticks();
        while (ticks() < t1 + 60 && max_frames < 0) {
            if (x11_read_event(&c, &ev, 0) > 0 &&
                (note_error(&ev) || ev.type == X11_EV_KeyPress))
                goto done;
        }
        if (t1 == t0 && max_frames < 0)
            break;                      /* no timer: do not spin */
    }
done:
    x11_close(&c);
    printf("XSYSMON OK %d frames\n", frame);
    return 0;
}

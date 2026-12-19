/* vidmode -- report or set THIS maux console's video geometry (M6 workstation).
 *
 *   vidmode            report the live mode (e.g. 80x24 vt)
 *   vidmode status     same
 *   vidmode 40|80      switch geometry (rows stay 24); exit 0 on success,
 *                      1 if the kernel refused (an impossible escape is
 *                      ignored, detected by reading SYS_TTYGEO back)
 *   vidmode -h|--help  usage (exit 0); other args: usage (exit 2)
 *
 * Zero kernel bytes: setting a mode is a WRITE of the private CSI
 * ESC [ <cols> ; <rows> ; <disc> v to this tty, exactly like maux's own
 * src/bin/vidmode.s (docs/VIDMODE.md sec 2). The kernel derives the backend
 * (40x24 -> BK40, 80x24 -> BKN8). The safety rule from A2-511 holds: this
 * NEVER pokes $C00C/$C00D (byelaunch.s:482 documents that clearing COL80
 * garbles maux's 80-col console); only the documented escape is used.
 *
 * A stdout that is not a console is refused before writing anything, by
 * probing SYS_TTYGEO first (an escape into a redirected file helps nobody).
 */
#include <kstat.h>
#include <stdio.h>
#include <string.h>

#include "vidmode_common.h"

static const char *USAGE =
    "usage: vidmode [status | 40 | 80]\n"
    "  vidmode          report this console's video mode\n"
    "  vidmode 40       switch to 40x24\n"
    "  vidmode 80       switch to 80x24\n";

/* Read the live console geometry via SYS_TTYGEO (fd 1). Returns 0 or -1. */
static int probe(int *cols, int *rows, int *disc)
{
    struct maux_ttygeo g;
    if (maux_ttygeo(1, &g) < 0)
        return -1;
    *cols = g.cols;
    *rows = g.rows;
    *disc = g.extra;                    /* 4th byte = discipline */
    return 0;
}

int main(int argc, char *argv[])
{
    struct vm_req r;
    int cols, rows, disc;
    char seq[24], msg[32];

    if (vm_parse(argc, argv, &r) != 0) {
        fputs(USAGE, stderr);
        return 2;
    }
    if (r.verb == VM_HELP) {
        fputs(USAGE, stdout);
        return 0;
    }
    if (probe(&cols, &rows, &disc) != 0) {
        fputs("vidmode: stdout is not a console\n", stderr);
        return 1;
    }
    if (r.verb == VM_REPORT) {
        vm_format_status(cols, rows, disc, msg, sizeof msg);
        printf("%s\n", msg);
        return 0;
    }

    /* Setter: write the documented CSI, flush (stdio holds escapes until a CR
     * at a tty), then verify with SYS_TTYGEO. */
    vm_build_seq(seq, sizeof seq, r.cols, r.rows, r.disc);
    fputs(seq, stdout);
    fflush(stdout);
    if (probe(&cols, &rows, &disc) != 0 || !vm_verify(r.cols, cols)) {
        fputs("vidmode: refused\n", stderr);
        return 1;
    }
    vm_format_status(cols, rows, disc, msg, sizeof msg);
    printf("%s\n", msg);
    return 0;
}

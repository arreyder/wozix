/* vidmode_common.h -- pure CLI/decision core for the maux vidmode utility.
 *
 * Zero maux dependencies (plain ISO C), so vidmode_host_test.c exercises the
 * exact parsing/decision logic that ships on the 6502.
 *
 * Wire contract (authoritative: maux docs/VIDMODE.md sec 2 and the kernel's
 * own src/bin/vidmode.s): setting a mode is a WRITE of the private CSI
 *   ESC [ <cols> ; <rows> ; <disc> [ ; <surface> ] v
 * (rows are always 24 in V1; disc 0 = keep, 1 = vt, 2 = apple). The kernel
 * IGNORES an impossible escape rather than erroring, so the program must
 * verify with SYS_TTYGEO afterwards and report "refused" itself.
 */
#ifndef MAUX_VIDMODE_COMMON_H
#define MAUX_VIDMODE_COMMON_H

#include <stdio.h>
#include <string.h>

enum { VM_REPORT = 0, VM_SET = 1, VM_HELP = 2, VM_BAD = 3 };

struct vm_req {
    int verb;
    int cols;   /* VM_SET: 40 or 80 */
    int rows;   /* always 24 in V1 */
    int disc;   /* 0 = keep, 1 = vt, 2 = apple */
};

/* Parse argv into *r. Returns 0, or -1 (verb = VM_BAD) for a usage error:
 * unknown token, "40 80" contradiction, or too many words. */
static int vm_parse(int argc, char **argv, struct vm_req *r)
{
    r->verb = VM_REPORT;
    r->cols = 0;
    r->rows = 24;
    r->disc = 0;
    if (argc <= 1)
        return 0;                       /* bare vidmode: report */
    if (argc > 2) {
        r->verb = VM_BAD;
        return -1;
    }
    if (strcmp(argv[1], "status") == 0)
        return 0;                       /* report */
    if (strcmp(argv[1], "40") == 0) {
        r->verb = VM_SET;
        r->cols = 40;
        return 0;
    }
    if (strcmp(argv[1], "80") == 0) {
        r->verb = VM_SET;
        r->cols = 80;
        return 0;
    }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        r->verb = VM_HELP;
        return 0;
    }
    r->verb = VM_BAD;
    return -1;
}

/* Build the setter CSI (no surface param): "\033[<cols>;<rows>;<disc>v". */
static int vm_build_seq(char *buf, unsigned cap, int cols, int rows, int disc)
{
    return snprintf(buf, cap, "\033[%d;%d;%dv", cols, rows, disc);
}

/* The decision: a request succeeded only if the live geometry read back from
 * SYS_TTYGEO matches what was asked (the kernel silently ignores an
 * impossible escape). want <= 0 is not a geometry request. */
static int vm_verify(int want_cols, int got_cols)
{
    return want_cols > 0 && got_cols == want_cols;
}

/* Human status: "<cols>x<rows> <disc>"; disc < 0 prints geometry only. */
static void vm_format_status(int cols, int rows, int disc, char *buf, unsigned cap)
{
    const char *d = disc == 1 ? "vt" : disc == 2 ? "apple" : 0;
    if (d && cap)
        snprintf(buf, cap, "%dx%d %s", cols, rows, d);
    else
        snprintf(buf, cap, "%dx%d", cols, rows);
}

#endif /* MAUX_VIDMODE_COMMON_H */

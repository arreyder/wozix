/* crtinhibit.h -- /tmp/crtblank.inhibit probe shared by crtblank --status
 * and mshwrap's idle-blanking guard (A2-4135, A2-4144).
 *
 * Unlike crtblank_core.h/crtidle_core.h this header performs guest I/O:
 * it opens the inhibit file, reads its raw bytes (maux fds >= 3 are not
 * text-normalized, so crtidle_core.h masks & 0x7F while parsing), and
 * probes a numeric PID with raw SYS_KILL(pid, 0).  It is included only by
 * crtblank.c and mshwrap.c, never by msh.c (which stays zero-byte for
 * A2-4135).
 *
 * The probe result lets both callers apply the same policy:
 *   CI_INHIBIT_NONE   no file (or open failed): blanking is not inhibited
 *   CI_INHIBIT_MANUAL empty/whitespace-only file: manual inhibit
 *   CI_INHIBIT_LIVE   valid PID, live OR probe error other than ERR_SRCH:
 *                     stay inhibited (fail safe, parity between the two)
 *   CI_INHIBIT_STALE  valid PID, raw SYS_KILL returned ERR_SRCH (or PID
 *                     > 255, outside the kernel's 8-bit pid space):
 *                     mshwrap unlinks and blanks, --status reports active
 *   CI_INHIBIT_BAD    malformed, >32 bytes, or read() error: mshwrap
 *                     unlinks and blanks, --status reports active
 *
 * Raw SYS_KILL is used instead of libc kill(pid, 0): the kernel answers
 * ERR_SRCH (0xE7) for an unused/zombie/out-of-range slot, ERR_INVAL
 * (0xE1) for the root tier and ERR_PERM (0xF1) for another user.  The
 * SDK's __osmaperrno maps 0xE7 to E2BIG, so errno cannot distinguish a
 * stale slot; the raw kernel error can, matching sdk/maux/common/
 * wpu_slot1_stream.c's liveness fallback.  Any other error is treated
 * as live/inhibited so a transient kernel error cannot disable phosphor
 * protection.
 */
#ifndef CRTINHIBIT_H
#define CRTINHIBIT_H

#include <errno.h>
#include <fcntl.h>
#include <maux.h>
#include <unistd.h>

#include "crtidle_core.h"

#define CI_SYS_KILL 13
#define CI_ERR_SRCH 0xE7u

enum {
    CI_INHIBIT_NONE = 0,
    CI_INHIBIT_MANUAL = 1,
    CI_INHIBIT_LIVE = 2,
    CI_INHIBIT_STALE = 3,
    CI_INHIBIT_BAD = 4
};

static int ci_pid_live(int pid)
{
    unsigned char p[2];
    unsigned r;

    if (pid <= 0 || pid > 255)
        return 0;               /* outside the kernel's 8-bit pid range */
    p[0] = (unsigned char)pid;
    p[1] = 0;
    r = maux_syscall_a(CI_SYS_KILL, p);
    if (!(r & 0x100u))
        return 1;
    return (unsigned char)r != CI_ERR_SRCH;
}

static int ci_inhibit_probe(void)
{
    char buf[CI_INHIBIT_MAX_BYTES + 1];
    int fd, n = 0, pid = 0, r;

    fd = open(CI_INHIBIT_PATH, O_RDONLY);
    if (fd < 0)
        return CI_INHIBIT_NONE;
    while (n < (int)sizeof buf) {
        int w = (int)read(fd, buf + n,
                          (unsigned)(sizeof buf - (unsigned)n));
        if (w < 0) {
            if (errno == EINTR)
                continue;
            (void)close(fd);
            return CI_INHIBIT_BAD;
        }
        if (w == 0)
            break;
        n += w;
    }
    (void)close(fd);
    if (n == (int)sizeof buf)
        return CI_INHIBIT_BAD;  /* oversize file: never parse a prefix */
    r = ci_parse_inhibit_pid(buf, (unsigned)n, &pid);
    if (r < 0)
        return CI_INHIBIT_BAD;
    if (r == 0)
        return CI_INHIBIT_MANUAL;
    return ci_pid_live(pid) ? CI_INHIBIT_LIVE : CI_INHIBIT_STALE;
}

#endif /* CRTINHIBIT_H */

/* mesg -- let write and wall reach this session, or not (A2-896).
 *
 *   mesg [y|n]       with no argument, say which
 *
 * The flag is in the session's record in /var/run/utmp, which only root can
 * write: the program is set-user-ID root (mode 4755) and finds the record by
 * the caller's session, so it can change no one else's. A shell with no
 * session record (root's console after boot) has nothing to set. */
#include <string.h>
#include <unistd.h>

#include <kstat.h>
#include <maux.h>
#include <tinyfmt.h>

#include "session.h"
#include "utmp.h"

int main(int argc, char **argv)
{
    static struct utmp_ent u[UT_MAX];
    pid_t s = getsid(getpid());
    unsigned char sid = s > 0 ? (unsigned char)s : 0; /* A2-3519: -1 is not session 255 */
    int i, n, hit = -1, p;

    if (argc > 2 || (argc == 2 && strcmp(argv[1], "y") && strcmp(argv[1], "n"))) {
        tf_puts(2, "usage: mesg [y|n]\n");
        return 2;
    }
    for (p = 0; p < 2 && hit < 0; p++) {
        n = ut_read(utmp_paths[p], u, UT_MAX);
        for (i = 0; i < n && sid; i++)
            if (u[i].getty == sid) {
                hit = i;
                break;
            }
        if (hit >= 0)
            break;
    }
    if (hit < 0) {
        tf_puts(2, "mesg: this session has no record in utmp\n");
        return 2;
    }
    if (argc == 1) {
        tf_puts(1, u[hit].nomsg ? "is n\n" : "is y\n");
        return u[hit].nomsg ? 1 : 0;
    }
    u[hit].nomsg = argv[1][0] == 'n';
    if (ut_update(utmp_paths[p], u[hit].line, &u[hit])) {
        tf_puts(2, "mesg: cannot write utmp\n");
        return 2;
    }
    return u[hit].nomsg ? 1 : 0;
}

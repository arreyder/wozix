/* write -- send what you type to another user's terminal (A2-896).
 *
 *   write user [tty]
 *
 * The user and terminal come from /var/run/utmp (login and getty write it);
 * with no tty the user's first live session is used. What is typed on
 * standard input goes to that terminal a line at a time, under a header that
 * says who is writing and from where, until end of file. A user who has said
 * `mesg n` is not written to, unless it is root writing. For root's own
 * console, which has no login record, name it: `write root tty1`.
 *
 * Nothing stops a program from opening /dev/ttyN itself: a device has no owner
 * or mode here. This is the courtesy, not the lock. */

#include "cli_help.h"
#include <fcntl.h>
#include <pwd.h>
#include <string.h>
#include <unistd.h>

#include <kstat.h>
#include <maux.h>
#include <tinyfmt.h>

#include "msg_core.h"
#include "session.h"
#include "ttyname.h"
#include "utmp.h"

static int alive(unsigned char pid)
{
    struct maux_pstat s;

    return !maux_pstat(pid, &s) && s.state != MAUX_PCB_UNUSED &&
           s.state != MAUX_PCB_ZOMBIE;
}

static int send_to(const char *line, const char *buf, int n)
{
    char path[16];
    int fd, put;

    strcpy(path, "/dev/");
    strncat(path, line, 9);
    fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    put = (int)write(fd, buf, (unsigned)n);
    close(fd);
    return put == n ? 0 : -1;
}

/* who is writing, and from which line */
static __attribute__((noinline)) void whoami(char *name, int cap, char *line)
{
    static struct utmp_ent u[UT_MAX];
    int n = ut_read_any(u, UT_MAX), i;
    pid_t s = getsid(getpid());
    unsigned char sid = s > 0 ? (unsigned char)s : 0; /* A2-3519: -1 is not session 255 */
    struct passwd *pw;

    tty_of_fd(0, line);
    for (i = 1; i < 3 && line[0] == '?'; i++)   /* stdin may be a pipe */
        tty_of_fd(i, line);
    for (i = 0; i < n && sid; i++)
        if (u[i].getty == sid) {
            strncpy(name, u[i].user, (unsigned)cap - 1);
            name[cap - 1] = 0;
            strncpy(line, u[i].line, 5);
            line[5] = 0;
            return;
        }
    pw = getpwuid(getuid());
    strncpy(name, pw ? pw->pw_name : "?", (unsigned)cap - 1);
    name[cap - 1] = 0;
}

/* The live record of `user` (on `want`, if given): its index in u, or -1. */
static __attribute__((noinline)) int find_session(const struct utmp_ent *u, int n,
                                                  const char *user, const char *want)
{
    int i;

    for (i = 0; i < n; i++)
        if (!strcmp(u[i].user, user) && alive(u[i].pid) &&
            (!want || !strcmp(u[i].line, want)))
            return i;
    return -1;
}

/* What is typed on standard input, a line at a time, to the terminal. */
static __attribute__((noinline)) void converse(const char *to)
{
    static char text[96], line[80];
    int got, k, len;

    for (;;) {
        k = 0;
        got = 1;
        while (k < (int)sizeof line - 1) {
            got = (int)read(0, line + k, 1);
            if (got != 1 || line[k] == '\n')
                break;
            k++;
        }
        if (got != 1 && !k)
            break;
        len = msg_line(text, sizeof text, line, k);
        if (send_to(to, text, len))
            break;
    }
    send_to(to, "EOF\r\n", 5);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: write user [tty]\n");
        return 0;
    }
    static struct utmp_ent u[UT_MAX];
    static char from[16], myline[8], head[96];
    const char *want = argc > 2 ? argv[2] : 0, *to;
    int n, hit, len, nomsg = 0;

    if (argc < 2 || argc > 3 || argv[1][0] == '-') {
        tf_puts(2, "usage: write user [tty]\n");
        return 2;
    }
    if (want && !msg_line_ok(want)) {
        tf_puts(2, "write: not a terminal name\n");
        return 2;
    }
    n = ut_read_any(u, UT_MAX);
    hit = find_session(u, n, argv[1], want);
    if (hit >= 0) {
        to = u[hit].line;
        nomsg = u[hit].nomsg;
    } else if (want && !strcmp(argv[1], "root")) {
        to = want;                      /* the console, which has no record */
    } else {
        tf_puts(2, "write: ");
        tf_puts(2, argv[1]);
        tf_puts(2, " is not logged in\n");
        return 1;
    }
    if (!msg_allowed(nomsg, getuid() == 0)) {
        tf_puts(2, "write: ");
        tf_puts(2, argv[1]);
        tf_puts(2, " has messages turned off\n");
        return 1;
    }
    whoami(from, sizeof from, myline);
    len = msg_header(head, sizeof head, from, myline, 0);
    if (!len || send_to(to, head, len)) {
        tf_puts(2, "write: cannot write to ");
        tf_puts(2, to);
        tf_nl(2);
        return 1;
    }
    converse(to);
    return 0;
}

/* wall -- write to every terminal (A2-896).
 *
 *   wall [message...]        the message is the arguments, or standard input
 *
 * Every live session in /var/run/utmp, and each of the four consoles that has
 * no session of its own on it (root's, after boot), gets the message under a
 * header. A session whose user said `mesg n` is skipped unless root is
 * calling. Anyone may run it; what a terminal does with it is up to the
 * terminal (see write.c on locks). */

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

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: wall [message...]\n");
        return 0;
    }
    static struct utmp_ent u[UT_MAX];
    static char body[320];
    char head[96], from[16], myline[8], name[8];
    int i, k, n, len = 0, sent = 0, root = getuid() == 0, covered, hlen;
    struct passwd *pw;

    if (argc > 1 && argv[1][0] == '-') {
        tf_puts(2, "usage: wall [message...]\n");
        return 2;
    }
    for (i = 1; i < argc; i++) {
        if (i > 1)
            body[len++] = ' ';
        k = (int)strlen(argv[i]);
        if (len + k + 2 >= (int)sizeof body)
            k = (int)sizeof body - 3 - len;
        memcpy(body + len, argv[i], (unsigned)k);
        len += k;
    }
    if (argc == 1) {                    /* standard input, to end of file */
        while (len < (int)sizeof body - 3) {
            int got = (int)read(0, body + len, 1);

            if (got != 1)
                break;
            len++;
        }
    }
    {   /* the message as terminal lines: its newlines are line ends */
        static char out[360];
        int o = 0, start = 0;

        for (i = 0; i <= len; i++)
            if (i == len || body[i] == '\n') {
                if (i > start || i < len)
                    o += msg_line(out + o, (int)sizeof out - o, body + start, i - start);
                start = i + 1;
            }
        memcpy(body, out, (unsigned)o);
        len = o;
    }
    tty_of_fd(0, myline);
    pw = getpwuid(getuid());
    strncpy(from, pw ? pw->pw_name : "?", sizeof from - 1);
    from[sizeof from - 1] = 0;
    hlen = msg_header(head, sizeof head, from, myline, 0);

    n = ut_read_any(u, UT_MAX);
    for (i = 0; i < n; i++) {
        if (!alive(u[i].pid) || !msg_line_ok(u[i].line) ||
            !msg_allowed(u[i].nomsg, root))
            continue;
        if (!send_to(u[i].line, head, hlen) && !send_to(u[i].line, body, len))
            sent++;
    }
    for (k = 1; k <= 4; k++) {          /* the consoles no session is on */
        strcpy(name, "tty");
        name[3] = (char)('0' + k);
        name[4] = 0;
        covered = 0;
        for (i = 0; i < n; i++)
            if (!strcmp(u[i].line, name) && alive(u[i].pid))
                covered = 1;
        if (!covered && !send_to(name, head, hlen) && !send_to(name, body, len))
            sent++;
    }
    return sent ? 0 : 1;
}

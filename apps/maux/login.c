/* login -- start a session as a user (A2-893).
 *
 *   login [-f] [-r] [-l LINE] [user]
 *
 * Asks for the name and the password (the password is not echoed on a
 * terminal), checks it against /etc/passwd, and, as root, drops to the user's
 * gid and uid, goes to the home directory and runs the login shell with
 * HOME, USER, LOGNAME, SHELL and PATH set. When the shell ends so does login.
 * The session is noted in /var/run/utmp (as the console it is typed at, tty1-tty4) for who and w. Three tries, then it
 * gives up. Unless getty started it (it is in getty's session already), login
 * leads a session of its own (A2-896): when the shell ends, what it left
 * running -- a job in the background -- gets SIGHUP, then SIGKILL. -f (no password) is for the script that already knows who it is.
 *
 * Only root can drop to another user, so login is installed 0700, root's:
 * getty starts it (getty -l) and root types it at the console. Boot still goes
 * straight to root's msh; nothing runs login unless asked. The -r option
 * gives the authenticated shell interactive input when stdin is a pipe. */

#include "cli_help.h"
#include <errno.h>
#include <stdlib.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <kstat.h>
#include <maux.h>
#include <tinyfmt.h>

#include "pwdb.h"
#include "session.h"
#include "ttyname.h"
#include "utmp.h"

static char env_home[64], env_user[40], env_logname[40], env_shell[44];
static char env_path[] = "PATH=/bin";
static char *envp[7];

static sess_id_t sid;                   /* the session login leads, 0 if getty does */
static int remote_input;                 /* interactive shell over inetd's pipe */

static int run_shell(const struct pwdb_ent *e)
{
    char *argv[3];
    int pid, status, n = 0;

    if (setgid((gid_t)e->gid) || setuid((uid_t)e->uid)) {
        tf_puts(2, "login: cannot change to that user\n");
        return 1;
    }
    if (chdir(e->dir))
        chdir("/");
    strcpy(env_home, "HOME=");
    strncat(env_home, e->dir, sizeof env_home - 6);
    strcpy(env_user, "USER=");
    strncat(env_user, e->name, sizeof env_user - 6);
    strcpy(env_logname, "LOGNAME=");
    strncat(env_logname, e->name, sizeof env_logname - 9);
    strcpy(env_shell, "SHELL=");
    strncat(env_shell, e->shell, sizeof env_shell - 7);
    envp[n++] = env_home;
    envp[n++] = env_user;
    envp[n++] = env_logname;
    envp[n++] = env_shell;
    envp[n++] = env_path;
    envp[n] = 0;
    argv[0] = (char *)e->shell;
    /* "-i" is the pipe workaround (A2-1293): on a terminal -- notably
     * a PTY slave from inetd/getty -P (A2-1383) -- the shell must see
     * a tty so it stages raw mode and registers fg jobs. */
    argv[1] = (remote_input && !isatty(0)) ? (char *)"-i" : 0;
    argv[2] = 0;
    pid = maux_spawn(e->shell, argv, 0, envp);
    if (pid < 0) {
        tf_puts(2, "login: cannot run ");
        tf_puts(2, e->shell);
        tf_nl(2);
        return 1;
    }
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        maux_sigdispatch();
    if (sid)
        sess_hangup(sid, (sess_id_t)getpid());
    return (status >> 8) & 0xFF;
}

/* the record for who and w, written while we are still root; the pid is
 * ours, which lives as long as the session */
static void note_session(const struct pwdb_ent *e, const char *line)
{
    struct utmp_ent u;
    time_t now;
    pid_t s;

    memset(&u, 0, sizeof u);
    u.type = UT_USER;
    u.pid = (unsigned char)getpid();
    /* the session id, which is who `mesg` and `write` know a session by:
     * getty's if getty started login, else login's own pid (run_shell starts it) */
    s = getsid(getpid());
    u.getty = (unsigned char)(s > 0 ? s : getpid()); /* A2-3519: -1 is not 255 */
    strncpy(u.line, line, UT_LINE - 1);
    strncpy(u.user, e->name, UT_NAME - 1);
    now = time(0);
    u.login = now == (time_t)-1 ? 0 : (unsigned long)now;
    ut_write(&u);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: login [-f] [-r] [-l line] [user]\n");
        return 0;
    }
    static struct pwdb_ent e;
    char name[24], pass[PW_MAXLEN + 2];
    char ttybuf[8];
    const char *line = "tty1", *want = 0;
    int i, force = 0, tries, known, lopt = 0;
    pid_t s;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-f")) {
            force = 1;
        } else if (!strcmp(argv[i], "-r")) {
            remote_input = 1;
        } else if (!strcmp(argv[i], "-l") && i + 1 < argc) {
            line = argv[++i];
            lopt = 1;
        } else if (argv[i][0] != '-' && !want) {
            want = argv[i];
        } else {
            tf_puts(2, "usage: login [-f] [-r] [-l line] [user]\n");
            return 2;
        }
    }
    if (getuid() != 0) {
        tf_puts(2, "login: only root can log anyone in\n");
        return 1;
    }
    tty_of_fd(0, ttybuf);                       /* the console it is typed at */
    if (ttybuf[0] != '?' && line[0] == 't' && !lopt)
        line = ttybuf;
    for (tries = 0; tries < 3; tries++) {
        if (want && !tries) {
            strncpy(name, want, sizeof name - 1);
            name[sizeof name - 1] = 0;
        } else {
            tf_puts(1, "login: ");
            if (pw_readline(name, sizeof name, 1))
                return 1;
        }
        if (!name[0])
            continue;
        pass[0] = 0;
        known = !pwdb_load() && !pwdb_find(name, &e);
        if (!force || !known) {
            tf_puts(1, "Password: ");
            if (pw_readline(pass, sizeof pass, 0))
                return 1;
            tf_nl(1);
        }
        if (known && (force || pw_check(e.hash, pass))) {
            pw_wipe(pass, sizeof pass);
            note_session(&e, line);
            s = getsid(getpid()); /* A2-3519: error -1 is not "in getty's" */
            if (s <= 0)                 /* not in getty's: a session of its own */
                sid = (sess_id_t)(setsid() > 0 ? getpid() : 0);
            return run_shell(&e);
        }
        pw_wipe(pass, sizeof pass);
        sleep(1);
        tf_puts(1, "Login incorrect\n");
    }
    return 1;
}

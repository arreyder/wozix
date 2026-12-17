/* su -- run a shell as another user (A2-893).
 *
 *   su [user]          default root
 *
 * Asks for that user's password (not echoed on a terminal), then drops to the
 * user's gid and uid and runs their shell with HOME, USER, LOGNAME and SHELL
 * set; the shell's directory is the one you are in. The program is set-user-ID
 * root (mode 4755): a process has one uid here, so su cannot tell root from
 * anyone else who ran it, and always asks. Root, who can start a shell as
 * anyone, has login -f. */

#include "cli_help.h"
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

#include "pwdb.h"

static char env_home[64], env_user[40], env_logname[40], env_shell[44];
static char env_path[] = "PATH=/bin";
static char *envp[7];

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: su [user]\n");
        return 0;
    }
    static struct pwdb_ent e;
    char pass[PW_MAXLEN + 2], *sh[2];
    const char *who = argc > 1 ? argv[1] : "root";
    int pid, status, n = 0;

    if (argc > 2 || (argc > 1 && argv[1][0] == '-')) {
        tf_puts(2, "usage: su [user]\n");
        return 2;
    }
    if (getuid() != 0) {
        tf_puts(2, "su: not set-user-ID root\n");
        return 1;
    }
    tf_puts(1, "Password: ");
    if (pw_readline(pass, sizeof pass, 0))
        return 1;
    tf_nl(1);
    if (pwdb_load() || pwdb_find(who, &e) || !pw_check(e.hash, pass)) {
        pw_wipe(pass, sizeof pass);
        sleep(1);
        tf_puts(2, "su: Authentication failure\n");
        return 1;
    }
    pw_wipe(pass, sizeof pass);
    if (setgid((gid_t)e.gid) || setuid((uid_t)e.uid)) {
        tf_puts(2, "su: cannot change to that user\n");
        return 1;
    }
    strcpy(env_home, "HOME=");
    strncat(env_home, e.dir, sizeof env_home - 6);
    strcpy(env_user, "USER=");
    strncat(env_user, e.name, sizeof env_user - 6);
    strcpy(env_logname, "LOGNAME=");
    strncat(env_logname, e.name, sizeof env_logname - 9);
    strcpy(env_shell, "SHELL=");
    strncat(env_shell, e.shell, sizeof env_shell - 7);
    envp[n++] = env_home;
    envp[n++] = env_user;
    envp[n++] = env_logname;
    envp[n++] = env_shell;
    envp[n++] = env_path;
    envp[n] = 0;
    sh[0] = e.shell;
    sh[1] = 0;
    pid = maux_spawn(e.shell, sh, 0, envp);
    if (pid < 0) {
        tf_puts(2, "su: cannot run ");
        tf_puts(2, e.shell);
        tf_nl(2);
        return 1;
    }
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        maux_sigdispatch();
    return (status >> 8) & 0xFF;
}

/* passwd -- change a password (A2-893).
 *
 *   passwd [user]
 *
 * Asks for the account's old password (not echoed on a terminal; skipped if
 * it has none), then the new one twice, and writes /etc/passwd under a lock
 * (pwdb.h: a whole new file renamed into place). Without a name it changes
 * $LOGNAME's. The program is set-user-ID root (mode 4755), which is the only
 * way /etc is writable for a user; since it cannot tell who ran it, the old
 * password is always asked, root's runs included -- root resets a lost one
 * with chpasswd. */

#include "cli_help.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <kstat.h>
#include <maux.h>
#include <tinyfmt.h>

#include "pwdb.h"

#define PW_MIN 4

static char old[PW_MAXLEN + 2], one[PW_MAXLEN + 2], two[PW_MAXLEN + 2];

static int change(int argc, char **argv)
{
    static struct pwdb_ent e;
    char field[PW_FIELD], salt[5];
    struct maux_tickinfo ti;
    const char *who = argc > 1 ? argv[1] : getenv("LOGNAME");
    unsigned long v;
    int i, r;

    if (argc > 2 || (argc > 1 && argv[1][0] == '-')) {
        tf_puts(2, "usage: passwd [user]\n");
        return 2;
    }
    if (!who || !*who) {
        tf_puts(2, "passwd: whose? give a user name\n");
        return 1;
    }
    if (getuid() != 0) {
        tf_puts(2, "passwd: not set-user-ID root\n");
        return 1;
    }
    if (pwdb_load() || pwdb_find(who, &e)) {
        tf_puts(2, "passwd: no such user\n");
        return 1;
    }
    if (e.hash[0]) {
        tf_puts(1, "Old password: ");
        if (pw_readline(old, sizeof old, 0))
            return 1;
        tf_nl(1);
        if (!pw_check(e.hash, old)) {
            sleep(1);
            tf_puts(2, "passwd: Authentication failure\n");
            return 1;
        }
    }
    tf_puts(1, "New password: ");
    if (pw_readline(one, sizeof one, 0))
        return 1;
    tf_nl(1);
    tf_puts(1, "Retype new password: ");
    if (pw_readline(two, sizeof two, 0))
        return 1;
    tf_nl(1);
    if (strcmp(one, two)) {
        tf_puts(2, "passwd: the two do not match; password unchanged\n");
        return 1;
    }
    if (strlen(one) < PW_MIN || strlen(one) > PW_MAXLEN) {
        tf_puts(2, "passwd: use 4 to 24 characters; password unchanged\n");
        return 1;
    }
    /* a salt from the clock and the pid: it only has to differ */
    v = maux_tick(&ti) == 0 ? ti.ticks : 0;
    v = v * 2654435761UL + (unsigned long)getpid() * 40503UL;
    for (i = 0; i < 4; i++) {
        salt[i] = pw_alpha[(v >> (6 * i + 3)) & 63];
    }
    salt[4] = 0;
    pw_hash(one, salt, field);
    r = pwdb_set_hash(who, field);
    if (r) {
        tf_puts(2, r == -2 ? "passwd: /etc/passwd is locked; try again\n"
                           : "passwd: cannot update /etc/passwd\n");
        return 1;
    }
    tf_puts(1, "passwd: password updated\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: passwd [user]\n");
        return 0;
    }
    int r = change(argc, argv);

    pw_wipe(old, sizeof old);
    pw_wipe(one, sizeof one);
    pw_wipe(two, sizeof two);
    return r;
}

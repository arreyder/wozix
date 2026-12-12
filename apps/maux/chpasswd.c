/* chpasswd -- set a password without knowing the old one (A2-893).
 *
 *   chpasswd user [password]
 *
 * With no password given it asks twice. For root: the program is installed
 * 0700, root's, so nobody else can run it; nothing here checks who runs it. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <kstat.h>
#include <maux.h>
#include <tinyfmt.h>

#include "pwdb.h"

static char one[PW_MAXLEN + 2], two[PW_MAXLEN + 2];

static int change(int argc, char **argv)
{
    char field[PW_FIELD], salt[5];
    struct maux_tickinfo ti;
    const char *pass = argc > 2 ? argv[2] : 0;
    unsigned long v;
    int i, r;

    if (argc < 2 || argc > 3) {
        tf_puts(2, "usage: chpasswd user [password]\n");
        return 2;
    }
    if (!pass) {
        tf_puts(1, "New password: ");
        if (pw_readline(one, sizeof one, 0))
            return 1;
        tf_nl(1);
        tf_puts(1, "Retype new password: ");
        if (pw_readline(two, sizeof two, 0))
            return 1;
        tf_nl(1);
        if (strcmp(one, two)) {
            tf_puts(2, "chpasswd: the two do not match\n");
            return 1;
        }
        pass = one;
    }
    if (strlen(pass) > PW_MAXLEN) {
        tf_puts(2, "chpasswd: at most 24 characters\n");
        return 1;
    }
    v = maux_tick(&ti) == 0 ? ti.ticks : 0;
    v = v * 2654435761UL + (unsigned long)getpid() * 40503UL;
    for (i = 0; i < 4; i++)
        salt[i] = pw_alpha[(v >> (6 * i + 3)) & 63];
    salt[4] = 0;
    if (!*pass) {
        field[0] = 0;                   /* an empty password: none */
    } else {
        pw_hash(pass, salt, field);
    }
    r = pwdb_set_hash(argv[1], field);
    if (r) {
        tf_puts(2, r == -1 ? "chpasswd: no such user\n"
                           : "chpasswd: cannot update /etc/passwd\n");
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    int r = change(argc, argv);

    pw_wipe(one, sizeof one);
    pw_wipe(two, sizeof two);
    return r;
}

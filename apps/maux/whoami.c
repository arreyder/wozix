/* whoami -- print the effective user name (A2-705, A2-3519).
 * Falls back to the numeric euid when /etc/passwd has no entry.
 * A failed SYS_CRED credential read is an error (exit 1), never uid 0/root.
 * Exit: 0 ok, 1 credentials unavailable, 2 usage (any operand is an error). */
#include "tinyfmt.h"

#include "id_common.h"

int main(int argc, char **argv)
{
    const char *user;
    struct passwd *pw;
    uid_t uid;

    if (single_user_parse(argc, argv, &user) != 0 || user) {
        tf_puts(2, "usage: whoami\n");
        return 2;
    }
    if (maux_getcred(&uid, 0) < 0) {
        tf_puts(2, "whoami: cannot read credentials\n");
        return 1;
    }
    pw = getpwuid(uid);
    if (pw)
        tf_puts(1, pw->pw_name);
    else
        tf_u32(1, (unsigned long)uid);
    tf_nl(1);
    return 0;
}

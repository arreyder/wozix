/* whoami -- print the effective user name (A2-705).
 * Falls back to the numeric euid when /etc/passwd has no entry.
 * Exit: 0 ok, 2 usage (any operand is an error). */
#include "tinyfmt.h"

#include "id_common.h"

int main(int argc, char **argv)
{
    const char *user;
    struct passwd *pw;

    if (single_user_parse(argc, argv, &user) != 0 || user) {
        tf_puts(2, "usage: whoami\n");
        return 2;
    }
    pw = getpwuid(geteuid());
    if (pw)
        tf_puts(1, pw->pw_name);
    else
        tf_u32(1, (unsigned long)geteuid());
    tf_nl(1);
    return 0;
}

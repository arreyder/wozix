/* groups -- print the groups a user belongs to (A2-705).
 *
 *   groups [user]
 *
 * Primary group plus every /etc/group whose member list names the
 * user (see id_common.h for the single-user-kernel caveat). Unknown
 * group ids fall back to numeric. Exit: 0 ok, 1 unknown user, 2 usage.
 */
#include "tinyfmt.h"

#include "id_common.h"

int main(int argc, char **argv)
{
    const char *user;
    struct id_target t;
    int i;

    if (single_user_parse(argc, argv, &user) != 0) {
        tf_puts(2, "usage: groups [user]\n");
        return 2;
    }
    i = id_resolve(user, &t);
    if (i != 0) {
        if (i == -2) {
            tf_puts(2, "groups: cannot read credentials\n");
            return 1;
        }
        tf_puts(2, "groups: ");
        tf_puts(2, user);
        tf_puts(2, ": no such user\n");
        return 1;
    }
    for (i = 0; i < t.ngroups; i++) {
        struct group *gr;
        if (i)
            tf_putc(1, ' ');
        gr = getgrgid((gid_t)t.groups[i]);
        if (gr)
            tf_puts(1, gr->gr_name);
        else
            tf_u32(1, t.groups[i]);
    }
    tf_nl(1);
    return 0;
}

/* id -- user and group identity (A2-705, M7+ Minix userland).
 *
 *   id [-u] [-g] [-G] [-n] [user]
 *
 * Default: uid=<n>(<name>) [euid=...] gid=<n>(<name>) [egid=...]
 * groups=<n>(<name>),...  (-u/-g print just the effective id, -G the
 * group list, -n names instead of numbers; -n alone prints the name.)
 * For a named user, egid/groups derive from its passwd entry + group
 * membership (no kernel credential store yet — see id_common.h).
 * Exit: 0 ok, 1 unknown user, 2 usage.
 */

#include "cli_help.h"
#include "tinyfmt.h"

#include "id_common.h"

static void print_id_name(unsigned id, int is_group)
{
    if (is_group) {
        struct group *gr = getgrgid((gid_t)id);
        if (gr) {
            tf_puts(1, gr->gr_name);
            return;
        }
    } else {
        struct passwd *pw = getpwuid((uid_t)id);
        if (pw) {
            tf_puts(1, pw->pw_name);
            return;
        }
    }
    tf_u32(1, id);
}

static void print_group_list(struct id_target *t, int names)
{
    int i, first = 1;
    for (i = 0; i < t->ngroups; i++) {
        if (!first)
            tf_putc(1, ' ');
        first = 0;
        if (names)
            print_id_name(t->groups[i], 1);
        else
            tf_u32(1, t->groups[i]);
    }
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: id [-u] [-g] [-G] [-n] [user]\n");
        return 0;
    }
    struct id_opts o;
    struct id_target t;
    int i;

    if (id_parse(argc, argv, &o) != 0) {
        tf_puts(2, "usage: id [-u] [-g] [-G] [-n] [user]\n");
        return 2;
    }
    i = id_resolve(o.user, &t);
    if (i != 0) {
        if (i == -2) {
            tf_puts(2, "id: cannot read credentials\n");
            return 1;
        }
        tf_puts(2, "id: ");
        tf_puts(2, o.user);
        tf_puts(2, ": no such user\n");
        return 1;
    }
    if (o.show_u || o.show_g || o.show_G) {
        int printed = 0;
        if (o.show_u) {
            if (o.names && t.have_name)
                tf_puts(1, t.name);
            else
                tf_u32(1, t.euid);
            printed = 1;
        }
        if (o.show_g) {
            if (printed)
                tf_putc(1, ' ');
            if (o.names)
                print_id_name(t.egid, 1);
            else
                tf_u32(1, t.egid);
            printed = 1;
        }
        if (o.show_G) {
            if (printed)
                tf_putc(1, ' ');
            print_group_list(&t, o.names);
        }
        tf_nl(1);
        return 0;
    }
    if (o.names) {
        if (t.have_name)
            tf_puts(1, t.name);
        else
            tf_u32(1, t.euid);
        tf_nl(1);
        return 0;
    }
    tf_puts(1, "uid=");
    tf_u32(1, t.uid);
    tf_putc(1, '(');
    print_id_name(t.uid, 0);
    tf_putc(1, ')');
    if (t.euid != t.uid) {
        tf_puts(1, " euid=");
        tf_u32(1, t.euid);
        tf_putc(1, '(');
        print_id_name(t.euid, 0);
        tf_putc(1, ')');
    }
    tf_puts(1, " gid=");
    tf_u32(1, t.gid);
    tf_putc(1, '(');
    print_id_name(t.gid, 1);
    tf_putc(1, ')');
    if (t.egid != t.gid) {
        tf_puts(1, " egid=");
        tf_u32(1, t.egid);
        tf_putc(1, '(');
        print_id_name(t.egid, 1);
        tf_putc(1, ')');
    }
    tf_puts(1, " groups=");
    for (i = 0; i < t.ngroups; i++) {
        if (i)
            tf_putc(1, ',');
        tf_u32(1, t.groups[i]);
        tf_putc(1, '(');
        print_id_name(t.groups[i], 1);
        tf_putc(1, ')');
    }
    tf_nl(1);
    return 0;
}

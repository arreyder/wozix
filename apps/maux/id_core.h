/* id_core.h -- id(1)/groups(1) argument parsing (A2-705). Pure C. */
#ifndef ID_CORE_H
#define ID_CORE_H

struct id_opts {
    int show_u;                           /* -u: user id only */
    int show_g;                           /* -g: group id only */
    int show_G;                           /* -G: supplementary groups only */
    int names;                            /* -n: names instead of numbers */
    const char *user;                     /* optional operand, NULL = self */
};

/* id [-u] [-g] [-G] [-n] [--] [user]. At most one operand. */
int id_parse(int argc, char **argv, struct id_opts *out)
{
    int i = 1, ops = 0;
    if (!out)
        return -1;
    out->show_u = 0;
    out->show_g = 0;
    out->show_G = 0;
    out->names = 0;
    out->user = (const char *)0;
    while (i < argc) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] && a[1] != '-') {
            int j;
            for (j = 1; a[j]; j++) {
                if (a[j] == 'u') out->show_u = 1;
                else if (a[j] == 'g') out->show_g = 1;
                else if (a[j] == 'G') out->show_G = 1;
                else if (a[j] == 'n') out->names = 1;
                else return -1;
            }
            i++;
        } else if (a[0] == '-' && a[1] == '-' && a[2] == '\0') {
            i++;
            break;
        } else if (a[0] == '-' && a[1]) {
            return -1;
        } else {
            break;
        }
    }
    while (i < argc) {
        if (ops == 0)
            out->user = argv[i];
        ops++;
        i++;
    }
    return ops <= 1 ? 0 : -1;
}

/* groups [user]: at most one operand, no flags. whoami shares the
 * stricter shape via single_user_parse with allow_none handled by the
 * caller (whoami rejects any operand itself). */
int single_user_parse(int argc, char **argv, const char **user_out)
{
    int i = 1, ops = 0;
    const char *user = (const char *)0;
    if (!user_out)
        return -1;
    while (i < argc) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] == '-' && a[2] == '\0') {
            i++;
            break;
        }
        if (a[0] == '-' && a[1])
            return -1;
        break;
    }
    while (i < argc) {
        if (ops == 0)
            user = argv[i];
        ops++;
        i++;
    }
    if (ops > 1)
        return -1;
    *user_out = user;
    return 0;
}

#define ID_MAX_GROUPS 16

/* Add gid to the list if absent and below cap; returns new count. */
int id_add_group(unsigned *list, int count, unsigned gid)
{
    int i;
    if (!list || count < 0 || count >= ID_MAX_GROUPS)
        return count;
    for (i = 0; i < count; i++)
        if (list[i] == gid)
            return count;
    list[count] = gid;
    return count + 1;
}

/* Does the comma-built member array (grp.c shape) contain name? */
int id_group_has_member(char **members, const char *name)
{
    int i;
    if (!members || !name)
        return 0;
    for (i = 0; members[i] && i < ID_MAX_GROUPS; i++) {
        const char *a = members[i];
        const char *b = name;
        while (*a && *b && *a == *b) {
            a++;
            b++;
        }
        if (*a == '\0' && *b == '\0')
            return 1;
    }
    return 0;
}

#endif /* ID_CORE_H */

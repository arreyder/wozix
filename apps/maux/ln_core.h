/* ln_core.h -- ln(1)/readlink(1) argument parsing (A2-697). Pure C. */
#ifndef LN_CORE_H
#define LN_CORE_H

struct ln_opts {
    int symbolic;
    int force;
    const char *target;                   /* ln: existing/source name */
    const char *link_name;                /* ln: name to create */
};

struct readlink_opts {
    int canonical;                        /* -f */
    const char *path;
};

/* ln [-s] [-f] [--] target link_name. Combined flags ("-sf") accepted.
 * Returns 0 and fills *out, or -1 (usage). Exactly two operands. */
int ln_parse(int argc, char **argv, struct ln_opts *out)
{
    int i = 1, ops = 0;
    const char *opv[2];
    if (!out)
        return -1;
    out->symbolic = 0;
    out->force = 0;
    out->target = (const char *)0;
    out->link_name = (const char *)0;
    while (i < argc) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] && a[1] != '-') {
            int j;
            for (j = 1; a[j]; j++) {
                if (a[j] == 's') out->symbolic = 1;
                else if (a[j] == 'f') out->force = 1;
                else return -1;
            }
            i++;
        } else if (a[0] == '-' && a[1] == '-' && a[2] == '\0') {
            i++;
            break;
        } else if (a[0] == '-' && a[1]) {
            return -1;
        } else {
            if (ops < 2)
                opv[ops] = a;
            ops++;
            i++;
        }
    }
    while (i < argc) {
        if (ops < 2)
            opv[ops] = argv[i];
        ops++;
        i++;
    }
    if (ops != 2)
        return -1;
    out->target = opv[0];
    out->link_name = opv[1];
    return 0;
}

/* readlink [-f] [--] path. Exactly one operand. */
int readlink_parse(int argc, char **argv, struct readlink_opts *out)
{
    int i = 1, ops = 0;
    const char *path = (const char *)0;
    if (!out)
        return -1;
    out->canonical = 0;
    out->path = (const char *)0;
    while (i < argc) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] && a[1] != '-') {
            int j;
            for (j = 1; a[j]; j++) {
                if (a[j] == 'f') out->canonical = 1;
                else return -1;
            }
            i++;
        } else if (a[0] == '-' && a[1] == '-' && a[2] == '\0') {
            i++;
            break;
        } else if (a[0] == '-' && a[1]) {
            return -1;
        } else {
            if (ops == 0)
                path = a;
            ops++;
            i++;
        }
    }
    while (i < argc) {
        if (ops == 0)
            path = argv[i];
        ops++;
        i++;
    }
    if (ops != 1)
        return -1;
    out->path = path;
    return 0;
}

#endif /* LN_CORE_H */

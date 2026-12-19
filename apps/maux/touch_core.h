/* touch_core.h -- touch(1) argument parsing (A2-699). Pure C. */
#ifndef TOUCH_CORE_H
#define TOUCH_CORE_H

struct touch_opts {
    int no_create;                        /* -c: never create missing files */
};

/* Parse [-c] [--] path... (at least one operand). *first = first operand
 * index. Returns 0 or -1 (usage). */
int touch_parse(int argc, char **argv, struct touch_opts *out, int *first)
{
    int i = 1;
    if (!out || !first)
        return -1;
    out->no_create = 0;
    while (i < argc) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] && a[1] != '-') {
            int j;
            for (j = 1; a[j]; j++) {
                if (a[j] == 'c') out->no_create = 1;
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
    if (i >= argc)
        return -1;
    *first = i;
    return 0;
}

#endif /* TOUCH_CORE_H */

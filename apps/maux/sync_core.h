/* sync_core.h -- sync(1) argument parsing (A2-697). Pure C: sync takes no
 * operands (POSIX sync(1) flushes every filesystem); any argument that is
 * not a bare "--" is a usage error, matching the tiny CLI. */
#ifndef SYNC_CORE_H
#define SYNC_CORE_H

int sync_parse(int argc, char **argv)
{
    int i;
    (void)argv;
    if (argc < 1)
        return -1;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!(a[0] == '-' && a[1] == '-' && a[2] == '\0'))
            return -1;
    }
    return 0;
}

#endif /* SYNC_CORE_H */

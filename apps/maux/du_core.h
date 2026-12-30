/* du_core.h -- du(1) argument parsing + block accounting (A2-699). Pure C. */
#ifndef DU_CORE_H
#define DU_CORE_H

struct du_opts {
    int summarize;                        /* -s: only per-argument totals */
    int kilobs;                           /* -k: 1K blocks (our default too) */
    int all;                              /* -a: write a line for every file (A2-2249) */
};

/* Parse [-s] [-k] [--] [path...]. On success *first is the index of the
 * first operand (argc when none) and *nops the operand count. -1 = bad flag. */
int du_parse(int argc, char **argv, struct du_opts *out, int *first, int *nops)
{
    int i = 1;
    if (!out || !first || !nops)
        return -1;
    out->summarize = 0;
    out->kilobs = 0;
    out->all = 0;
    while (i < argc) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] && a[1] != '-') {
            int j;
            for (j = 1; a[j]; j++) {
                if (a[j] == 's') out->summarize = 1;
                else if (a[j] == 'k') out->kilobs = 1;
                else if (a[j] == 'a') out->all = 1;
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
    *first = i;
    *nops = argc - i;
    return 0;
}

/* st_blocks counts 512-byte units on both the SDK and POSIX hosts; du
 * reports in 1 KiB blocks, rounding each file up. */
unsigned long du_kb_from_blocks512(unsigned long blocks512)
{
    return (blocks512 + 1UL) / 2UL;
}

#endif /* DU_CORE_H */

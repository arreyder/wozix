/* POSIX getopt (cc65 has one; LLVM-MOS's common libc does not). Clustered
 * flags, "o:" arguments attached or separate, "--", and a leading ':' in
 * optstring to return ':' for a missing argument. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

char *optarg;
int optind = 1, opterr = 1, optopt;
static int pos = 1;

int getopt(int argc, char *const argv[], const char *opts)
{
    const char *a, *o;
    optarg = 0;
    if (optind >= argc || !(a = argv[optind]) || a[0] != '-' || !a[1])
        return -1;
    if (a[1] == '-' && !a[2]) {
        ++optind;
        return -1;
    }
    optopt = a[pos];
    if (optopt == ':' || (o = strchr(opts, optopt)) == 0) {
        if (opterr && *opts != ':')
            fprintf(stderr, "%s: illegal option -- %c\n", argv[0], optopt);
        if (!a[++pos]) {
            ++optind;
            pos = 1;
        }
        return '?';
    }
    if (o[1] == ':') {
        if (a[pos + 1])
            optarg = (char *)a + pos + 1;
        else if (optind + 1 < argc)
            optarg = argv[++optind];
        else {
            ++optind;
            pos = 1;
            if (*opts == ':')
                return ':';
            if (opterr)
                fprintf(stderr, "%s: option requires an argument -- %c\n", argv[0], optopt);
            return '?';
        }
        ++optind;
        pos = 1;
        return optopt;
    }
    if (!a[++pos]) {
        ++optind;
        pos = 1;
    }
    return optopt;
}

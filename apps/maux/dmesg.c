/* dmesg -- print (or clear) the maux boot/kernel message log.
 *
 *   dmesg [-c] [-n lines] [-f file]
 *
 * Prints /usr/log/dmesg by default; -n N prints only the last N lines and -c
 * truncates the file after printing. The file is normally populated at boot by
 * scripts/rc-dmesg-snippet.sh via `logger -t boot -f /usr/log/dmesg`.
 * Logic lives in logfmt.h (lf_tail); build with mos-maux-clang.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "logfmt.h"

static void usage(void)
{
    fprintf(stderr, "usage: dmesg [-c] [-n lines] [-f file]\n");
}

int main(int argc, char *argv[])
{
    const char *file = "/usr/log/dmesg";
    long nlines = 0;
    int clear = 0, i;

    for (i = 1; i < argc; ++i) {
        char *a = argv[i];
        if (strcmp(a, "-c") == 0)
            clear = 1;
        else if (strcmp(a, "-n") == 0 && i + 1 < argc)
            nlines = strtol(argv[++i], 0, 10);
        else if (strcmp(a, "-f") == 0 && i + 1 < argc)
            file = argv[++i];
        else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage();
            return 0;
        } else {
            usage();
            return 2;
        }
    }
    if (lf_tail(file, nlines, clear, stdout) < 0) {
        fprintf(stderr, "dmesg: cannot read %s\n", file);
        return 1;
    }
    return 0;
}

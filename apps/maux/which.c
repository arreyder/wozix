/* which -- locate a command in PATH (A2-1070).
 *
 *   which name...
 *
 * For each name: a name with a '/' is checked as it is; otherwise every
 * directory in $PATH (default /bin:/usr/bin) is tried in order. A hit must
 * be a regular file that is executable. The first hit is printed. Exit:
 * 0 every name was found, 1 at least one was not, 2 usage.
 */
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "tinyfmt.h"
#include "which_core.h"

#define WC_DEFAULT_PATH "/bin:/usr/bin"

/* A command is a regular file the SDK access(X_OK) accepts. That access()
 * is a stat() plus an owner-execute test, so one stat() answers both
 * (A2-1930: was stat() + access(), two lookups per PATH candidate). */
static int wc_is_command(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 && wc_mode_is_command((unsigned)st.st_mode);
}

int main(int argc, char **argv)
{
    static char dir[WC_PATH_MAX], cand[WC_PATH_MAX];
    const char *path;
    int i, missing = 0;

    if (argc < 2) {
        tf_puts(2, "usage: which name...\n");
        return 2;
    }
    path = getenv("PATH");
    if (!path || !*path)
        path = WC_DEFAULT_PATH;
    for (i = 1; i < argc; i++) {
        unsigned pos = 0;
        int found = 0;

        if (strchr(argv[i], '/')) {
            if (wc_is_command(argv[i])) {
                tf_puts(1, argv[i]);
                tf_nl(1);
                found = 1;
            }
        } else {
            while (wc_next(path, &pos, dir, sizeof dir)) {
                if (wc_join(dir, argv[i], cand, sizeof cand))
                    continue;
                if (wc_is_command(cand)) {
                    tf_puts(1, cand);
                    tf_nl(1);
                    found = 1;
                    break;
                }
            }
        }
        if (!found)
            missing = 1;
    }
    return missing ? 1 : 0;
}

/* mktemp -- make a unique temporary name (A2-655).
 *
 *   mktemp [-d] [-p dir] [template]
 *
 *   -d        make a directory instead of a file
 *   -p dir    use dir/tmp.XXXXXX instead of /tmp/tmp.XXXXXX
 *
 * The template's last run of at least six X's is replaced with a name derived
 * from the tick counter, the pid and the attempt number, and each candidate is
 * created with O_CREAT|O_EXCL (or mkdir) so a collision is retried rather than
 * clobbered. Prints the path; exit 1 on failure, 2 on usage.
 *
 * 0 kernel bytes: one file/dir create and the tick call, all existing.
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "mktemp_core.h"

static unsigned long ticks(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) == 0 ? t.ticks : 0;
}

static void usage(void)
{
    fputs("usage: mktemp [-d] [-p dir] [template]\n", stderr);
}

/* O_EXCL makes "the name exists" an error instead of a clobber, which is the
 * whole point: a collision must move on to the next candidate. */
static int mk_create_path(void *ctx, const char *path)
{
    int isdir = *(int *)ctx;
    int fd;

    if (isdir)
        return mkdir(path, 0700) == 0 ? 0 : 1;
    fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0)
        return 1;
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    static char tmpl[MK_MAX_PATH];
    static char out[MK_MAX_PATH];
    const char *dir = 0, *given = 0;
    unsigned long seed;
    int isdir = 0, i, n;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0) {
            isdir = 1;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            dir = argv[++i];
        } else if (argv[i][0] == '-' && argv[i][1] && !given) {
            usage();
            return 2;
        } else if (!given) {
            given = argv[i];
        } else {
            usage();
            return 2;
        }
    }

    if (given) {
        n = snprintf(tmpl, sizeof tmpl, "%s", given);
    } else if (dir) {
        n = snprintf(tmpl, sizeof tmpl, "%s/tmp.XXXXXX", dir);
    } else {
        n = snprintf(tmpl, sizeof tmpl, "%s", MK_DEFAULT_TMPL);
    }
    if (n < 0 || n >= (int)sizeof tmpl) {
        fputs("mktemp: template or -p directory is too long\n", stderr);
        return 1;
    }

    seed = ticks() ^ ((unsigned long)getpid() << 8);
    if (!mk_try(mk_create_path, &isdir, tmpl, seed, MK_ATTEMPTS, out, sizeof out)) {
        fprintf(stderr, "mktemp: cannot create a unique name from %s after %d attempts\n",
                tmpl, MK_ATTEMPTS);
        return 1;
    }
    printf("%s\n", out);
    return 0;
}

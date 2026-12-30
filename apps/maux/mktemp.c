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

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "mktemp_core.h"
#include "tinyfmt.h"

/* Bounded string copy: like snprintf("%s") but -1 when src does not fit. */
static int copy_str(char *dst, int cap, const char *src)
{
    int i = 0;

    while (src[i]) {
        if (i >= cap - 1)
            return -1;
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
    return i;
}

/* dst = a + b, bounded; -1 when it does not fit. */
static int copy_join(char *dst, int cap, const char *a, const char *b)
{
    int n = copy_str(dst, cap, a);

    if (n < 0)
        return -1;
    if (copy_str(dst + n, cap - n, b) < 0)
        return -1;
    return n + (int)strlen(b);
}

static unsigned long ticks(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) == 0 ? t.ticks : 0;
}

static void usage(void)
{
    tf_puts(2, "usage: mktemp [-d] [-p dir] [template]\n");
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
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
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
        n = copy_str(tmpl, (int)sizeof tmpl, given);
    } else if (dir) {
        n = copy_join(tmpl, (int)sizeof tmpl, dir, "/tmp.XXXXXX");
    } else {
        n = copy_str(tmpl, (int)sizeof tmpl, MK_DEFAULT_TMPL);
    }
    if (n < 0) {
        tf_puts(2, "mktemp: template or -p directory is too long\n");
        return 1;
    }

    seed = ticks() ^ ((unsigned long)getpid() << 8);
    if (!mk_try(mk_create_path, &isdir, tmpl, seed, MK_ATTEMPTS, out, sizeof out)) {
        tf_puts(2, "mktemp: cannot create a unique name from ");
        tf_puts(2, tmpl);
        tf_puts(2, " after ");
        tf_u32(2, (unsigned long)MK_ATTEMPTS);
        tf_puts(2, " attempts\n");
        return 1;
    }
    tf_puts(1, out);
    tf_nl(1);
    return 0;
}

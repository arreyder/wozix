/* chown -- change file owner/group (A2-697, M7+ Minix userland).
 *
 *   chown owner[:group] file...
 *   chown :group file...
 *
 * Owner/group may be numeric ids or names resolved through the SDK
 * pwd/grp database (A2-705; the numeric/spec core stays in
 * chown_core.h, whose text parsers the host tests still exercise).
 * chown(2) is real since A2-732 (SYS_VSETATTR, Phase 4b): it works on
 * Minix paths and reports ENOSYS only on stock/pre-0024 kernels, which
 * this tool surfaces as "operation not supported" per file.
 * Exit: 0 ok, 1 any file failed, 2 usage/unknown user or group.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <grp.h>
#include <pwd.h>
#include "tinyfmt.h"

#include "chown_core.h"

/* Resolve one side: numeric ids via the chown_core digit helpers,
 * names via getpwnam/getgrnam. For a passwd user, *login_gid_out gets
 * the primary gid (for the "user:" form). */
static int resolve_side(const char *s, int n, int is_user,
                        long *id_out, long *login_gid_out)
{
    char buf[32];
    int i;
    if (n <= 0 || n >= (int)sizeof buf)
        return -1;
    for (i = 0; i < n; i++)
        buf[i] = s[i];
    buf[n] = '\0';
    if (co_all_digits(s, n)) {
        long v = co_num(s, n);
        if (v < 0)
            return -1;
        *id_out = v;
        return 0;
    }
    if (is_user) {
        struct passwd *pw = getpwnam(buf);
        if (!pw)
            return -1;
        *id_out = (long)pw->pw_uid;
        if (login_gid_out)
            *login_gid_out = (long)pw->pw_gid;
        return 0;
    }
    {
        struct group *gr = getgrnam(buf);
        if (!gr)
            return -1;
        *id_out = (long)gr->gr_gid;
        return 0;
    }
}

/* owner[:group] grammar identical to chown_core's chown_resolve. */
static int resolve_spec(const char *spec, struct chown_spec *out)
{
    const char *colon = 0;
    const char *p;
    long login_gid = -1;
    if (!spec || !out)
        return -1;
    out->uid = -1;
    out->gid = -1;
    for (p = spec; *p; p++) {
        if (*p == ':') {
            if (colon)
                return -1;
            colon = p;
        }
    }
    if (!colon)
        return resolve_side(spec, (int)(p - spec), 1, &out->uid, (long *)0);
    if (colon > spec) {
        if (resolve_side(spec, (int)(colon - spec), 1, &out->uid,
                         &login_gid) != 0)
            return -1;
    }
    if (colon[1] == '\0') {
        if (login_gid < 0)
            return -1;
        out->gid = login_gid;
        return 0;
    }
    return resolve_side(colon + 1, (int)(p - (colon + 1)), 0, &out->gid,
                        (long *)0);
}

static int unsupported(int e)
{
    return e == ENOSYS || e == EPERM || e == ENOTSUP;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_RESERVED_H)) {
        tf_puts(2, "usage: chown owner[:group] file...\n");
        return 0;
    }
    int i, rc = 0;
    struct chown_spec spec;

    if (argc < 3 || (argv[1][0] == '-' && argv[1][1])) {
        tf_puts(2, "usage: chown owner[:group] file...\n");
        return 2;
    }
    if (resolve_spec(argv[1], &spec) != 0) {
        tf_puts(2, "chown: unknown user or group '");
        tf_puts(2, argv[1]);
        tf_puts(2, "'\n");
        return 2;
    }
    for (i = 2; i < argc; i++) {
        uid_t uid = spec.uid < 0 ? (uid_t)-1 : (uid_t)spec.uid;
        gid_t gid = spec.gid < 0 ? (gid_t)-1 : (gid_t)spec.gid;
        if (chown(argv[i], uid, gid) != 0) {
            int e = errno;
            tf_puts(2, "chown: changing owner of '");
            tf_puts(2, argv[i]);
            if (unsupported(e))
                tf_puts(2, "': operation not supported on this filesystem\n");
            else {
                tf_puts(2, "': ");
                tf_i32(2, e);
                tf_puts(2, "\n");
            }
            rc = 1;
        }
    }
    return rc;
}

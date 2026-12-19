/* chmod -- change file mode bits (A2-697, M7+ Minix userland).
 *
 *   chmod [-R]... (not supported) mode file...
 *   chmod mode file...
 *
 * Mode is octal ("0755", "644") or symbolic ("u+x", "go-w", "a=r",
 * comma-separated); see chmod_core.h. Each file is stat()ed, the new mode
 * computed, then chmod(2) applied. Since A2-732 the SDK chmod tries
 * SYS_VSETATTR first (full mode bits on a Minix root, Phase 4b) and
 * falls back to the ProDOS access-byte mapping on "/" paths and stock
 * kernels; ENOSYS/EPERM/ENOTSUP from chmod(2) is a clean diagnostic.
 * Exit: 0 ok, 1 any file failed, 2 usage.
 */

#include "cli_help.h"
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include "tinyfmt.h"

#include "chmod_core.h"

static int unsupported(int e)
{
    return e == ENOSYS || e == EPERM || e == ENOTSUP;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: chmod mode file...\n");
        return 0;
    }
    int i, rc = 0, seen_dashdash = 0;
    const char *mode_spec = (const char *)0;
    int mode_idx = -1;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!seen_dashdash && a[0] == '-' && a[1] == '-' && a[2] == '\0') {
            seen_dashdash = 1;
            continue;
        }
        if (!seen_dashdash && a[0] == '-' && a[1]) {
            tf_puts(2, "usage: chmod mode file...\n");
            return 2;
        }
        mode_spec = a;
        mode_idx = i;
        break;
    }
    if (!mode_spec || mode_idx + 1 >= argc) {
        tf_puts(2, "usage: chmod mode file...\n");
        return 2;
    }
    /* Validate the mode now (octal needs no stat; symbolic validated per
     * file against its current mode, but a malformed spec fails fast). */
    {
        unsigned probe;
        if (chmod_apply(0644, 0, mode_spec, &probe) != 0) {
            tf_puts(2, "chmod: invalid mode '");
            tf_puts(2, mode_spec);
            tf_puts(2, "'\n");
            return 2;
        }
    }
    for (i = mode_idx + 1; i < argc; i++) {
        struct stat st;
        unsigned want;
        int is_dir;
        if (stat(argv[i], &st) != 0) {
            tf_puts(2, "chmod: cannot stat '");
            tf_puts(2, argv[i]);
            tf_puts(2, "': ");
            tf_i32(2, errno);
            tf_puts(2, "\n");
            rc = 1;
            continue;
        }
        is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
        if (chmod_apply((unsigned)st.st_mode, is_dir, mode_spec, &want) != 0) {
            tf_puts(2, "chmod: invalid mode '");
            tf_puts(2, mode_spec);
            tf_puts(2, "'\n");
            return 2;
        }
        if (chmod(argv[i], (mode_t)want) != 0) {
            int e = errno;
            tf_puts(2, "chmod: cannot change mode of '");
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

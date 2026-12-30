/* Host test for sdk/maux/common/at.c (N13 *at() wrappers).
 *
 * at.c depends only on libc entry points (open/stat/fstat/lstat/unlink/
 * rmdir/rename/mkdir) that Linux libc also provides with identical
 * signatures, so compiling it against the SYSTEM headers exercises the
 * exact dispatch/error logic the 6502 builds ship. AT_* values are the
 * Linux numbers by construction; the value asserts below pin that.
 *
 * Build & run from the repo root (no -I override: system headers win):
 *   cc -std=c99 -Wall -Wextra -O0 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 \
 *     -o /tmp/cattest_host apps/maux/cattest_host_test.c sdk/maux/common/at.c \
 *     && /tmp/cattest_host
 * (_FORTIFY_SOURCE=0 keeps glibc from redirecting openat calls past the
 * implementation under test to its fortified alias. -O0 keeps the host
 * compiler from hoisting a dereference above at_resolve()'s NULL check
 * under the libc nonnull attribute; the maux SDK headers carry no such
 * attribute, so the shipped -Os/-Oirs builds keep the check as written.
 * Verified: standalone at_resolve() object code retains testq/je.)
 */
#define _XOPEN_SOURCE 700 /* mkdtemp prototype under -std=c99 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "host_tmpdir.h"           /* A2-1698 */

static int failures;

static void check(int cond, const char *what)
{
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++failures;
    }
}

int main(void)
{
    char dir[1024], f1[2048], f2[2048], sub[2048];
    struct stat st;
    int fd, dfd;

    check(AT_FDCWD == -100 && AT_REMOVEDIR == 0x200 && AT_SYMLINK_NOFOLLOW == 0x100,
        "AT_* match Linux values");
    snprintf(dir, sizeof dir, "%s/cattest-XXXXXX", host_tmpdir());
    if (!mkdtemp(dir))
        return 2;
    snprintf(f1, sizeof f1, "%s/a.txt", dir);
    snprintf(f2, sizeof f2, "%s/b.txt", dir);
    snprintf(sub, sizeof sub, "%s/sub", dir);

    /* Supported flows: AT_FDCWD + absolute paths, all five calls. */
    fd = openat(AT_FDCWD, f1, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    check(fd >= 0, "openat AT_FDCWD create");
    if (fd >= 0) {
        check(write(fd, "at\n", 3) == 3, "write via openat fd");
        check(close(fd) == 0, "close");
    }
    check(fstatat(AT_FDCWD, f1, &st, 0) == 0, "fstatat absolute");
    check(S_ISREG(st.st_mode) && st.st_size == 3, "fstatat size+type");
    check(fstatat(AT_FDCWD, f1, &st, AT_SYMLINK_NOFOLLOW) == 0, "fstatat NOFOLLOW");
    check(renameat(AT_FDCWD, f1, AT_FDCWD, f2) == 0, "renameat move");
    check(mkdirat(AT_FDCWD, sub, 0755) == 0, "mkdirat");
    check(unlinkat(AT_FDCWD, f2, 0) == 0, "unlinkat file");
    check(unlinkat(AT_FDCWD, sub, AT_REMOVEDIR) == 0, "unlinkat REMOVEDIR");

    /* Error paths. */
    check(openat(1000, "rel", O_RDONLY) < 0 && errno == EBADF, "bad dirfd EBADF");
    check(unlinkat(1, "rel", 0) < 0 && errno == ENOTDIR, "non-dir dirfd ENOTDIR");
    dfd = open(dir, O_RDONLY | O_DIRECTORY);
    check(dfd >= 0, "open dir fd");
    if (dfd >= 0) {
        check(openat(dfd, "rel", O_RDONLY) < 0 && errno == ENOTSUP, "valid dirfd ENOTSUP");
        check(fstatat(dfd, "rel", &st, 0) < 0 && errno == ENOTSUP, "fstatat ENOTSUP");
        close(dfd);
    }
    check(fstatat(AT_FDCWD, f1, &st, 0x4000) < 0 && errno == EINVAL, "bad flags EINVAL");
    check(unlinkat(AT_FDCWD, sub, 0x4000) < 0 && errno == EINVAL, "bad rmdir flags EINVAL");
    /* Deliberate NULL probe (runtime NULL so the compiler cannot fold the
     * call into a trap via the libc nonnull attribute): must fail EINVAL. */
    check(openat(AT_FDCWD, getenv("CATEST_DEFINITELY_UNSET"), O_RDONLY) < 0 && errno == EINVAL,
        "NULL path EINVAL");
    check(openat(AT_FDCWD, "", O_RDONLY) < 0 && errno == EINVAL, "empty path EINVAL");

    rmdir(dir);
    if (failures)
        printf("cattest-host-test: %d FAILURES\n", failures);
    else
        printf("cattest-host-test: ALL PASS\n");
    return failures != 0;
}

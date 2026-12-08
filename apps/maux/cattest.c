/* cattest: N13 *at() guest test (AT_FDCWD + absolute paths + error paths).
 *
 * Builds under both SDK toolchains (cc65 + LLVM-MOS); keep locals small and
 * buffers in BSS. Prints CHECK lines and a CATTEST OK/FAILED verdict.
 * Runs in MAME on a disposable disk; leaves no files behind.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned checks, bad;

static void check(int cond, const char *what)
{
    if (cond) {
        printf("ok: %s\n", what);
        ++checks;
    } else {
        printf("FAIL: %s\n", what);
        ++bad;
    }
}

int main(void)
{
    struct stat st;
    int fd;

    /* AT_FDCWD create + absolute-path stat. */
    fd = openat(AT_FDCWD, "/tmp/cattest.txt", O_WRONLY | O_CREAT | O_TRUNC);
    check(fd >= 0, "openat AT_FDCWD create");
    if (fd >= 0) {
        check(write(fd, "at\n", 3) == 3, "write new file");
        check(close(fd) == 0, "close new file");
    }
    check(fstatat(AT_FDCWD, "/tmp/cattest.txt", &st, 0) == 0, "fstatat absolute");
    check(S_ISREG(st.st_mode) && st.st_size == 3, "fstatat size+type");
    check(fstatat(AT_FDCWD, "/tmp/cattest.txt", &st, AT_SYMLINK_NOFOLLOW) == 0,
        "fstatat NOFOLLOW");

    /* renameat + mkdirat + unlinkat (+AT_REMOVEDIR). */
    check(renameat(AT_FDCWD, "/tmp/cattest.txt", AT_FDCWD, "/tmp/cattest2.txt") == 0,
        "renameat move");
    check(mkdirat(AT_FDCWD, "/tmp/catdir", 0755) == 0, "mkdirat");
    check(renameat(AT_FDCWD, "/tmp/cattest2.txt", AT_FDCWD, "/tmp/catdir/moved.txt") == 0,
        "renameat into dir");
    check(unlinkat(AT_FDCWD, "/tmp/catdir/moved.txt", 0) == 0, "unlinkat file");
    check(unlinkat(AT_FDCWD, "/tmp/catdir", AT_REMOVEDIR) == 0, "unlinkat REMOVEDIR");

    /* Error paths: bad dirfd, non-dir dirfd, bad flags, NULL path. */
    check(openat(70, "rel", O_RDONLY) < 0 && errno == EBADF, "bad dirfd EBADF");
    check(unlinkat(1, "rel", 0) < 0 && errno == ENOTDIR, "non-dir dirfd ENOTDIR");
    check(fstatat(AT_FDCWD, "/tmp", &st, 0x4000) < 0 && errno == EINVAL, "bad flags EINVAL");
    check(unlinkat(AT_FDCWD, "/tmp", 0x4000) < 0 && errno == EINVAL, "bad rmdir flags EINVAL");
    check(openat(AT_FDCWD, (const char *)0, O_RDONLY) < 0 && errno == EINVAL, "NULL path EINVAL");
    check(stat("/tmp/cattest2.txt", &st) != 0, "renamed-away gone");
    check(stat("/tmp/catdir", &st) != 0, "removed dir gone");

    printf("cattest: %u checks, %u bad\n", checks, bad);
    printf("CATTEST %s\n", bad ? "FAILED" : "OK");
    return bad != 0;
}

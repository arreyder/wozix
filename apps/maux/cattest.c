/* cattest: N13 *at() guest test (AT_FDCWD + absolute paths + error paths).
 *
 * Builds under both SDK toolchains (cc65 + LLVM-MOS); keep locals small and
 * buffers in BSS. Prints CHECK lines and a CATTEST OK/FAILED verdict.
 * Runs in MAME on a disposable disk; leaves no files behind.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Compile-time proof that <limits.h> resolves to the maux overlay under both
 * guest toolchains (cc65's stock limits.h has no POSIX macros under -t none). */
#if defined(__CC65__) || defined(__mos__) || defined(__LLVM_MOS__)
#if PATH_MAX != 64
#error "maux SDK <limits.h>: PATH_MAX must be 64"
#endif
#if NAME_MAX != 30
#error "maux SDK <limits.h>: NAME_MAX must be 30"
#endif
#endif

static unsigned checks, bad;

static void check(int cond, const char *what)
{
    ++checks; /* count every check executed, not only the passing ones */
    if (cond) {
        printf("ok: %s\n", what);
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

    /* Same-directory renameat + mkdirat + unlinkat (+AT_REMOVEDIR).
     * ProDOS MLI_RENAME edits a directory entry in place, so renameat (like
     * rename) cannot cross directories: the cross-directory case must fail
     * cleanly and leave the source file where it was. */
    check(renameat(AT_FDCWD, "/tmp/cattest.txt", AT_FDCWD, "/tmp/cattest2.txt") == 0,
        "renameat move");
    check(mkdirat(AT_FDCWD, "/tmp/catdir", 0755) == 0, "mkdirat");
    check(renameat(AT_FDCWD, "/tmp/cattest2.txt", AT_FDCWD, "/tmp/catdir/moved.txt") < 0,
        "renameat cross-dir refused");
    check(stat("/tmp/cattest2.txt", &st) == 0 && S_ISREG(st.st_mode),
        "cross-dir source kept");
    fd = openat(AT_FDCWD, "/tmp/catdir/a.txt", O_WRONLY | O_CREAT | O_TRUNC);
    check(fd >= 0, "openat same-dir create");
    if (fd >= 0) {
        check(write(fd, "at\n", 3) == 3, "write same-dir file");
        check(close(fd) == 0, "close same-dir file");
    }
    check(renameat(AT_FDCWD, "/tmp/catdir/a.txt", AT_FDCWD, "/tmp/catdir/moved.txt") == 0,
        "renameat same-dir");
    check(stat("/tmp/catdir/a.txt", &st) != 0, "same-dir old gone");
    check(stat("/tmp/catdir/moved.txt", &st) == 0, "same-dir new present");
    check(unlinkat(AT_FDCWD, "/tmp/catdir/moved.txt", 0) == 0, "unlinkat file");
    check(unlinkat(AT_FDCWD, "/tmp/cattest2.txt", 0) == 0, "unlinkat stray source");
    check(unlinkat(AT_FDCWD, "/tmp/catdir", AT_REMOVEDIR) == 0, "unlinkat REMOVEDIR");

    /* Error paths: bad dirfd, non-dir dirfd, bad flags, NULL path. */
    check(openat(70, "rel", O_RDONLY) < 0 && errno == EBADF, "bad dirfd EBADF");
    check(unlinkat(1, "rel", 0) < 0 && errno == ENOTDIR, "non-dir dirfd ENOTDIR");
    check(fstatat(AT_FDCWD, "/tmp", &st, 0x4000) < 0 && errno == EINVAL, "bad flags EINVAL");
    check(unlinkat(AT_FDCWD, "/tmp", 0x4000) < 0 && errno == EINVAL, "bad rmdir flags EINVAL");
    check(openat(AT_FDCWD, (const char *)0, O_RDONLY) < 0 && errno == EINVAL, "NULL path EINVAL");
    check(stat("/tmp/cattest2.txt", &st) != 0, "renamed-away gone");
    check(stat("/tmp/catdir", &st) != 0, "removed dir gone");

    /* maux <limits.h> must expose the POSIX limits under both guest
     * toolchains (guarded out for the host compiler, which uses system
     * headers). PIPE_BUF stays >= so N19's PIPE_BUF=128 merges cleanly. */
#if defined(__CC65__) || defined(__mos__) || defined(__LLVM_MOS__)
    {
        /* volatile stops cc65 folding the macro comparisons (which would
         * warn "Result of comparison is always true"). */
        volatile unsigned lim;
        lim = PATH_MAX;
        check(lim == 64, "limits PATH_MAX 64");
        lim = NAME_MAX;
        check(lim == 30, "limits NAME_MAX 30");
        lim = LINE_MAX;
        check(lim == 256, "limits LINE_MAX 256");
        lim = PIPE_BUF;
        check(lim >= 1, "limits PIPE_BUF >= 1");
        lim = IOV_MAX;
        check(lim == 16, "limits IOV_MAX 16");
        lim = SYMLOOP_MAX;
        check(lim == 8, "limits SYMLOOP_MAX 8");
        lim = OPEN_MAX;
        check(lim == 8, "limits OPEN_MAX 8");
        lim = ARG_MAX;
        check(lim == 1024, "limits ARG_MAX 1024");
        lim = SSIZE_MAX;
        check(lim == 32767, "limits SSIZE_MAX 32767");
    }
#endif

    printf("cattest: %u checks, %u bad\n", checks, bad);
    printf("CATTEST %s\n", bad ? "FAILED" : "OK");
    return bad != 0;
}

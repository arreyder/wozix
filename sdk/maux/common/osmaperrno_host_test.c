/* Host test for sdk/maux/common/osmaperrno.c (A2-595).
 *
 * Compiles the SHIPPED file against the SDK's own headers with the host
 * compiler and checks the whole ProDOS/maux -> errno table, including the four
 * M7 VFS gap codes ($EC-$EF) A2-554 added and A2-595 re-expressed as an
 * 8-bit range check + 4-byte table (so neither toolchain grows a jump table
 * or a short-branch range).
 *
 *   cc -std=c99 -Wall -Wextra -O0 -I sdk/maux/include -I sdk/maux/common \
 *     -o /tmp/osmaperrno_host sdk/maux/common/osmaperrno_host_test.c \
 *     sdk/maux/common/osmaperrno.c && /tmp/osmaperrno_host
 *
 * Exit 0 iff every mapping is exact. No MAME, no emulator.
 */
#include <errno.h>
#include <stdio.h>

#include "internal.h"

unsigned char __oserror;   /* internal.h's non-CC65 OSERROR */
int _errno;                /* the SDK errno.h maps errno to _errno off-CC65 */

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
    struct {
        unsigned char code;
        int want;
        const char *why;
    } tab[] = {
        /* the M7 VFS gap codes (A2-554/A2-595) */
        { 0xEC, ENOTDIR,   "$EC gap -> ENOTDIR" },
        { 0xED, EISDIR,    "$ED gap -> EISDIR" },
        { 0xEE, ENOTEMPTY, "$EE gap -> ENOTEMPTY" },
        { 0xEF, EROFS,     "$EF gap -> EROFS" },
        /* the existing table, every case */
        { 0x00, 0,         "$00 -> 0" },
        { 0x27, EIO,       "$27 -> EIO" },
        { 0x2B, EACCES,    "$2B -> EACCES" },
        { 0x4E, EACCES,    "$4E -> EACCES" },
        { 0x40, ENOENT,    "$40 -> ENOENT" },
        { 0x44, ENOENT,    "$44 -> ENOENT" },
        { 0x45, ENOENT,    "$45 -> ENOENT" },
        { 0x46, ENOENT,    "$46 -> ENOENT" },
        { 0x47, EEXIST,    "$47 -> EEXIST" },
        { 0x48, ENOSPC,    "$48 -> ENOSPC" },
        { 0x49, ENOSPC,    "$49 -> ENOSPC" },
        { 0x4D, EINVAL,    "$4D -> EINVAL" },
        { 0x42, EMFILE,    "$42 -> EMFILE" },
        { 0xE9, EMFILE,    "$E9 -> EMFILE" },
        { 0x50, EBUSY,     "$50 -> EBUSY" },
        { 0x43, EBADF,     "$43 -> EBADF" },
        { 0x4A, EINVAL,    "$4A -> EINVAL" },
        { 0x4B, EINVAL,    "$4B -> EINVAL" },
        { 0x52, EINVAL,    "$52 -> EINVAL" },
        { 0x2F, ENODEV,    "$2F -> ENODEV" },
        { 0x51, EIO,       "$51 -> EIO" },
        { 0x5A, EIO,       "$5A -> EIO" },
        { 0x53, EINVAL,    "$53 -> EINVAL" },
        { 0xE3, ECHILD,    "$E3 -> ECHILD" },
        { 0xE5, EPIPE,     "$E5 -> EPIPE" },
        { 0xE7, E2BIG,     "$E7 -> E2BIG" },
        { 0xE8, EINTR,     "$E8 -> EINTR" },
        { 0xEB, ENOEXEC,   "$EB -> ENOEXEC" },
        { 0xE0, ENOMEM,    "$E0 -> ENOMEM" },
        { 0xE1, EINVAL,    "$E1 -> EINVAL" },
        { 0xE2, ENOSYS,    "$E2 -> ENOSYS" },
        { 0xE4, EAGAIN,    "$E4 -> EAGAIN" },
    };
    unsigned i;

    for (i = 0; i < sizeof tab / sizeof tab[0]; ++i) {
        int got = __osmaperrno(tab[i].code);
        if (got != tab[i].want)
            printf("FAIL: %s (got %d, want %d)\n", tab[i].why, got, tab[i].want);
        check(got == tab[i].want, tab[i].why);
    }

    /* the gap check must not disturb its neighbours or the unmapped default */
    check(__osmaperrno(0xEB) == ENOEXEC, "$EB stays ENOEXEC beside the gap codes");
    check(__osmaperrno(0xF0) == EUNKNOWN, "$F0 stays EUNKNOWN above the gap codes");
    check(__osmaperrno(0x01) == EUNKNOWN, "$01 unmapped -> EUNKNOWN");
    check(__osmaperrno(0xFF) == EUNKNOWN, "$FF unmapped -> EUNKNOWN");

    /* maux_fail()/maux_oserror() contract through the same mapping */
    errno = 0;
    check(maux_fail(0xEC) == -1, "maux_fail($EC) returns -1");
    check(errno == ENOTDIR, "maux_fail($EC) sets errno = ENOTDIR");
    check(maux_oserror() == 0xEC, "maux_oserror() reports the last code");
    errno = 0;
    maux_fail(0x47);
    check(errno == EEXIST, "maux_fail($47) sets errno = EEXIST");
    errno = 0;
    maux_fail(0xEF);
    check(errno == EROFS, "maux_fail($EF) sets errno = EROFS");

    printf("osmaperrno_host_test: %s\n", failures ? "FAIL" : "PASS");
    return failures != 0;
}

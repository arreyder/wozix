/* A2-1930 host test: pwd.c/grp.c open() amplification + cache contract.
 *
 * Built by scripts/test-a21930-sdk-io.sh with pwd.c, grp.c, pwd_parse.c
 * compiled under -Dopen=t_open -Dread=t_read -Dclose=t_close, so every file
 * access goes through the in-memory fakes below and is counted. No real /etc.
 *
 * Usage: pwd_cache_host_test [--expect-opens N]   (N = opens for 10+10
 * lookups; the script passes 2 for the cached SDK, and runs the A2-1924
 * base build without the flag only to report its count.)
 */
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *fake_passwd =
    "root:x:0:0:Super User:/root:/bin/msh\n"
    "alice:x:100:100:Alice:/home/alice:/bin/msh\n";
static const char *fake_group =
    "wheel:x:0:root\n"
    "users:x:100:alice,bob\n";

static int opens_passwd, opens_group, open_fd = -1;
static const char *open_src;
static size_t open_pos;

int t_open(const char *path, int flags, ...)
{
    (void)flags;
    if (!strcmp(path, "/etc/passwd") && fake_passwd) {
        opens_passwd++;
        open_src = fake_passwd;
    } else if (!strcmp(path, "/etc/group") && fake_group) {
        opens_group++;
        open_src = fake_group;
    } else {
        if (!strcmp(path, "/etc/passwd"))
            opens_passwd++;
        if (!strcmp(path, "/etc/group"))
            opens_group++;
        errno = ENOENT;
        return -1;
    }
    open_pos = 0;
    open_fd = 7;
    return open_fd;
}

long t_read(int fd, void *buf, unsigned long n)
{
    size_t left;
    if (fd != open_fd || !open_src)
        return -1;
    left = strlen(open_src) - open_pos;
    if (n > left)
        n = left;
    memcpy(buf, open_src + open_pos, n);
    open_pos += n;
    return (long)n;
}

int t_close(int fd)
{
    if (fd == open_fd) {
        open_fd = -1;
        open_src = 0;
    }
    return 0;
}

static int checks, fails;
static void check(int c, const char *what)
{
    checks++;
    if (!c) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

int main(int argc, char **argv)
{
    int expect = -1, i, total;
    struct passwd *pw;
    struct group *gr;

    if (argc == 3 && !strcmp(argv[1], "--expect-opens"))
        expect = atoi(argv[2]);

    /* 1. 10x getpwuid + 10x getgrgid: the A2-1924 N x open trap. */
    for (i = 0; i < 10; i++) {
        pw = getpwuid(i & 1 ? 100 : 0);
        check(pw && pw->pw_uid == (uid_t)(i & 1 ? 100 : 0), "getpwuid hit");
        gr = getgrgid(i & 1 ? 100 : 0);
        check(gr && gr->gr_gid == (gid_t)(i & 1 ? 100 : 0), "getgrgid hit");
    }
    total = opens_passwd + opens_group;
    printf("opens for 10 getpwuid + 10 getgrgid: passwd=%d group=%d total=%d\n",
           opens_passwd, opens_group, total);
    if (expect < 0) {
        printf("pwd_cache: %d checks, %d failed (count-only run)\n", checks, fails);
        return fails ? 1 : 0;
    }
    check(total == expect, "open count matches --expect-opens");

    /* 2. Results are still correct from the cache. */
    pw = getpwnam("alice");
    check(pw && pw->pw_uid == 100 && !strcmp(pw->pw_dir, "/home/alice"), "getpwnam alice");
    check(!getpwnam("nobody"), "getpwnam miss");
    gr = getgrnam("users");
    check(gr && gr->gr_mem[0] && !strcmp(gr->gr_mem[0], "alice") &&
          gr->gr_mem[1] && !strcmp(gr->gr_mem[1], "bob") && !gr->gr_mem[2],
          "getgrnam users members");
    check(opens_passwd == 1 && opens_group == 1, "name lookups reuse the cache");

    /* 3. getpwent iteration over the cache, then lookups still work. */
    setpwent();
    check(opens_passwd == 2, "setpwent re-reads the file");
    pw = getpwent();
    check(pw && !strcmp(pw->pw_name, "root"), "getpwent 1 = root");
    pw = getpwent();
    check(pw && !strcmp(pw->pw_name, "alice"), "getpwent 2 = alice");
    check(!getpwent(), "getpwent end");
    check(getpwuid(0) != 0 && opens_passwd == 2, "lookup after iteration is cached");

    /* 4. endpwent/endgrent invalidate: next lookup sees new file content. */
    fake_passwd = "carol:x:200:200:Carol:/home/carol:/bin/msh\n";
    check(getpwnam("carol") == 0, "stale cache until endpwent (documented)");
    endpwent();
    pw = getpwnam("carol");
    check(pw && pw->pw_uid == 200 && opens_passwd == 3, "endpwent -> re-read sees carol");
    fake_group = "staff:x:50:\n";
    endgrent();
    gr = getgrgid(50);
    check(gr && !gr->gr_mem[0] && opens_group == 2, "endgrent -> re-read sees staff");

    /* 5. A missing file is cached as missing too (one failed open). */
    fake_passwd = 0;
    endpwent();
    for (i = 0; i < 5; i++)
        check(!getpwuid(0), "missing passwd = no entry");
    check(opens_passwd == 4, "missing file: one open attempt, cached");
    check(!getpwent(), "getpwent on missing file");
    check(opens_passwd == 4, "getpwent reuses the cached miss");

    printf("pwd_cache: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

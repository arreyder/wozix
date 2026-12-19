/* credtest -- the credential and file permission checks, run on the card
 * (A2-893).
 *
 *   credtest              as root: set up /var/log/ct, run the three tests below
 *                         as three different users, clean up
 *   credtest as UID GID   drop to UID/GID and try what that user may and may
 *                         not do (the first form starts this)
 *
 * The users: 1000/100 owns the files, 1001/100 is in their group, 1002/200 is
 * neither. Every line is "ok NAME" or "FAIL NAME (errno)"; the last says how
 * many checks and how many failed. Exit status 0 if none. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

#define CREDDIR "/var/log/ct"

static int checks, failed;

static void report(int good, const char *name)
{
    int e = errno;

    checks++;
    if (good) {
        tf_puts(1, "ok ");
        tf_puts(1, name);
    } else {
        failed++;
        tf_puts(1, "FAIL ");
        tf_puts(1, name);
        tf_puts(1, " (errno ");
        tf_u32(1, (unsigned long)e);
        tf_putc(1, ')');
    }
    tf_nl(1);
}

/* an open for reading, or for writing and a byte written (a ProDOS open is
 * for either, so a write is refused at the write if the file can be read):
 * 1 if it worked, else 0 with errno */
static int can_open(const char *path, int wr)
{
    int fd = open(path, wr ? O_WRONLY : O_RDONLY), ok = 1;

    if (fd < 0)
        return 0;
    if (wr && write(fd, "x", 1) != 1)
        ok = 0;
    close(fd);
    return ok;
}

/* v in decimal into dst (at most 5 digits) */
static void num(char *dst, unsigned v)
{
    char t[6];
    int n = 0, k = 0;

    do
        t[n++] = (char)('0' + v % 10);
    while ((v /= 10) != 0);
    while (n)
        dst[k++] = t[--n];
    dst[k] = 0;
}

static int denied(void) { return errno == EACCES || errno == EPERM; }

/* -- as root: make the files ----------------------------------------------- */

static int make(const char *path, unsigned mode, unsigned uid, unsigned gid)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

    if (fd < 0)
        return -1;
    write(fd, "x\n", 2);
    close(fd);
    return chmod(path, (mode_t)mode) || chown(path, (uid_t)uid, (gid_t)gid);
}

static int makedir(const char *path, unsigned mode, unsigned uid, unsigned gid)
{
    return mkdir(path, 0755) || chmod(path, (mode_t)mode) ||
           chown(path, (uid_t)uid, (gid_t)gid);
}

static int setup(void)
{
    return makedir(CREDDIR, 0755, 0, 0) ||
           make(CREDDIR "/rw644", 0644, 1000, 100) ||
           make(CREDDIR "/r600", 0600, 1000, 100) ||
           make(CREDDIR "/g640", 0640, 1000, 100) ||
           make(CREDDIR "/o604", 0604, 1000, 100) ||
           makedir(CREDDIR "/priv", 0700, 1000, 100) ||
           make(CREDDIR "/priv/x", 0644, 1000, 100) ||
           makedir(CREDDIR "/shared", 0777, 0, 0) ||
           makedir(CREDDIR "/sticky", 01777, 0, 0) ||
           make(CREDDIR "/sticky/bobs", 0666, 1001, 100) ||
           make(CREDDIR "/sticky/roots", 0666, 0, 0);
}

static void cleanup(void)
{
    static const char *const files[] = {
        CREDDIR "/rw644", CREDDIR "/r600", CREDDIR "/g640", CREDDIR "/o604",
        CREDDIR "/priv/x", CREDDIR "/sticky/bobs", CREDDIR "/sticky/roots",
        CREDDIR "/sticky/x", CREDDIR "/shared/mine", 0
    };
    static const char *const dirs[] = {
        CREDDIR "/priv", CREDDIR "/shared", CREDDIR "/sticky", CREDDIR, 0
    };
    int i;

    for (i = 0; files[i]; i++)
        unlink(files[i]);
    for (i = 0; dirs[i]; i++)
        rmdir(dirs[i]);
}

/* -- as a user -------------------------------------------------------------- */

static void as_user(unsigned uid, unsigned gid)
{
    int owner = uid == 1000, group = uid == 1001, bob = uid == 1001;
    int fd;

    report(setgid((gid_t)gid) == 0, "root sets its gid");
    report(setuid((uid_t)uid) == 0, "root sets its uid");
    report(getuid() == uid && geteuid() == uid, "getuid is the uid");
    report(getgid() == gid && getegid() == gid, "getgid is the gid");
    report(setuid(0) == -1 && errno == EPERM, "setuid(0) is refused");
    report(setuid((uid_t)(uid + 1)) == -1 && errno == EPERM, "setuid(other) is refused");
    report(setuid((uid_t)uid) == 0, "setuid to the same uid is not");
    report(setgid(0) == -1 && errno == EPERM, "setgid(0) is refused");
    report(getuid() == uid && getgid() == gid, "and nothing changed");

    /* root's process (credtest's parent) is not theirs to signal */
    report(kill(getppid(), 0) == -1 && errno == EPERM, "kill: not root's process");
    report(kill(getpid(), 0) == 0, "kill: but their own");

    /* a child has its parent's ids, from fork and from spawn */
    {
        pid_t kid = fork();
        int status = -1;

        if (kid == 0)
            _exit(getuid() == uid && getgid() == gid ? 0 : 1);
        report(kid > 0 && waitpid(kid, &status, 0) == kid &&
               ((status >> 8) & 0xFF) == 0, "a forked child has the same uid and gid");
    }

    /* rw- r-- r-- */
    report(can_open(CREDDIR "/rw644", 0), "0644: read");
    report(can_open(CREDDIR "/rw644", 1) == owner, "0644: write only for the owner");
    /* rw- --- --- */
    report(can_open(CREDDIR "/r600", 0) == owner, "0600: read only for the owner");
    report(can_open(CREDDIR "/r600", 1) == owner, "0600: write only for the owner");
    if (!owner)
        report(denied(), "0600: EACCES");
    /* rw- r-- --- */
    report(can_open(CREDDIR "/g640", 0) == (owner || group), "0640: read for owner and group");
    report(can_open(CREDDIR "/g640", 1) == owner, "0640: write for the owner");
    /* rw- --- r-- */
    report(can_open(CREDDIR "/o604", 0) == (owner || (!group)),
           "0604: read for owner and other, not the group");

    /* a directory nobody else may search */
    report((chdir(CREDDIR "/priv") == 0) == owner, "0700 directory: chdir");
    chdir("/");
    report(can_open(CREDDIR "/priv/x", 0) == owner, "0700 directory: open inside");
    if (!owner)
        report(denied(), "0700 directory: EACCES");

    /* a directory they may not write */
    fd = open(CREDDIR "/new", O_WRONLY | O_CREAT, 0644);
    report(fd < 0 && denied(), "no create in a 0755 root directory");
    if (fd >= 0) {
        close(fd);
        unlink(CREDDIR "/new");
    }
    report(mkdir(CREDDIR "/newdir", 0755) == -1 && denied(), "no mkdir there");
    report(unlink(CREDDIR "/rw644") == -1 && denied(), "no unlink there");
    report(rename(CREDDIR "/rw644", CREDDIR "/moved") == -1 && denied(), "no rename there");

    /* one they may */
    fd = open(CREDDIR "/shared/mine", O_WRONLY | O_CREAT, 0644);
    report(fd >= 0, "create in a 0777 directory");
    if (fd >= 0) {
        write(fd, "x", 1);
        close(fd);
        report(unlink(CREDDIR "/shared/mine") == 0, "and they remove it");
    }

    /* a sticky one */
    report(unlink(CREDDIR "/sticky/roots") == -1 && denied(), "sticky: not root's file");
    report(rename(CREDDIR "/sticky/roots", CREDDIR "/sticky/x") == -1 && denied(),
           "sticky: not rename root's file");
    if (!bob) {
        report(unlink(CREDDIR "/sticky/bobs") == -1 && denied(), "sticky: not bob's file");
        report(rename(CREDDIR "/sticky/bobs", CREDDIR "/sticky/x") == -1 && denied(),
               "sticky: not rename bob's file");
    }
    fd = open(CREDDIR "/sticky/mine", O_WRONLY | O_CREAT, 0644);
    report(fd >= 0, "sticky: create their own");
    if (fd >= 0) {
        close(fd);
        report(rename(CREDDIR "/sticky/mine", CREDDIR "/sticky/x") == 0, "sticky: rename their own");
        report(unlink(CREDDIR "/sticky/x") == 0, "sticky: remove their own");
    }
    if (bob)
        report(unlink(CREDDIR "/sticky/bobs") == 0, "sticky: bob removes bob's file");

    /* mode and owner */
    report((chmod(CREDDIR "/rw644", 0600) == 0) == owner, "chmod: only the owner");
    if (owner)
        chmod(CREDDIR "/rw644", 0644);          /* for the users after */
    else
        report(denied(), "chmod: EACCES");
    report(chown(CREDDIR "/rw644", (uid_t)uid, (gid_t)gid) == -1 && denied(),
           "chown: nobody but root");
    {                                   /* the gid is the aux type: its owner's */
        struct maux_vsetattr a;

        a.path = CREDDIR "/rw644";
        a.mask = VSA_M_GID;
        a.mode = 0;
        a.uid = 0;
        a.gid = 100;
        a.mtime = 0;
        report((maux_vsetattr(&a) == 0) == owner, "the gid (aux type): only the owner's");
    }
}

int main(int argc, char **argv)
{
    char u[8], g[8];
    char *child[6];
    static const unsigned who[3][2] = { { 1000, 100 }, { 1002, 200 }, { 1001, 100 } };
    int i, pid, status;

    if (argc == 4 && !strcmp(argv[1], "as")) {
        as_user((unsigned)atoi(argv[2]), (unsigned)atoi(argv[3]));
        tf_puts(1, "credtest as ");
        tf_u32(1, (unsigned long)atoi(argv[2]));
        tf_puts(1, ": ");
        tf_u32(1, (unsigned long)checks);
        tf_puts(1, " checks, ");
        tf_u32(1, (unsigned long)failed);
        tf_puts(1, " failed\n");
        return failed != 0;
    }
    if (argc != 1) {
        tf_puts(2, "usage: credtest\n");
        return 2;
    }
    report(getuid() == 0 && getgid() == 0, "started as root");
    report(setup() == 0, "set up /var/log/ct");
    for (i = 0; i < 3; i++) {       /* the owner, a stranger, then bob (who removes a file) */
        child[0] = "/bin/credtest";
        child[1] = "as";
        child[2] = u;
        child[3] = g;
        child[4] = 0;
        num(u, who[i][0]);
        num(g, who[i][1]);
        pid = maux_spawn("/bin/credtest", child, 0, maux_environ);
        report(pid > 0, "spawn a user's test");
        if (pid > 0) {
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
                maux_sigdispatch();
            report(((status >> 8) & 0xFF) == 0, "and it passed");
        }
    }
    cleanup();
    tf_puts(1, "credtest: ");
    tf_u32(1, (unsigned long)checks);
    tf_puts(1, " checks, ");
    tf_u32(1, (unsigned long)failed);
    tf_puts(1, " failed\n");
    return failed != 0;
}

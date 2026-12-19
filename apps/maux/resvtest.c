/* resvtest -- root keeps a way in (A2-902). Run it as root.
 *
 * The kernel keeps ROOT_RESV (3) process banks and 3 open-file slots for uid
 * 0. This starts a copy of itself that drops to an ordinary user and takes
 * every bank and slot it can get (it is refused before the last ones), then
 * root, with all of that still held, spawns, opens and makes a pipe: if the
 * user had been able to take them, none of it could.
 *
 *   resvtest            the test; "resvtest: N checks, M failed"
 *   resvtest hog        (internal) the user's side
 *   resvtest nap        (internal) a process that holds its bank and a few files
 *   resvtest idle       (internal) one that holds only its bank
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

#define HOG_UID 1000
#define HOG_GID 100
#define MAXHOLD 64

static int checks, failed;

static void report(int good, const char *name)
{
    checks++;
    if (!good)
        failed++;
    tf_puts(1, good ? "ok " : "FAIL ");
    tf_puts(1, name);
    tf_nl(1);
}

static int start(const char *mode, const unsigned char *fdact)
{
    char *argv[3];

    argv[0] = (char *)"/bin/resvtest";
    argv[1] = (char *)mode;
    argv[2] = 0;
    return maux_spawn(argv[0], argv, fdact, maux_environ);
}

/* the user's side: fd 3 tells root it is done, fd 4 (read) says it may go */
static int hog(void)
{
    static int pids[MAXHOLD], fds[MAXHOLD];
    int np = 0, nf = 0, i, perr, ferr;
    char c = 'F';

    if (setgid(HOG_GID) || setuid(HOG_UID))
        return 2;
    for (;;) {
        int pid;

        if (np == MAXHOLD || (pid = start("nap", 0)) < 0)
            break;
        pids[np++] = pid;
    }
    perr = np == MAXHOLD ? 0 : errno;
    for (;;) {
        int fd;

        if (nf == MAXHOLD || (fd = open("/etc/passwd", O_RDONLY)) < 0)
            break;
        fds[nf++] = fd;
    }
    ferr = nf == MAXHOLD ? 0 : errno;
    tf_puts(1, "hog: ");
    tf_u32(1, (unsigned long)np);
    tf_puts(1, " processes (errno ");
    tf_u32(1, (unsigned long)perr);
    tf_puts(1, "), ");
    tf_u32(1, (unsigned long)nf);
    tf_puts(1, " files (errno ");
    tf_u32(1, (unsigned long)ferr);
    tf_puts(1, ")\n");
    if (write(3, &c, 1) != 1 || read(4, &c, 1) != 1)
        return 3;
    for (i = 0; i < np; i++)
        kill(pids[i], SIGKILL);
    for (i = 0; i < np; i++)
        wait(0);
    for (i = 0; i < nf; i++)
        close(fds[i]);
    return (np > 0 && perr && ferr) ? 0 : 1;
}

int main(int argc, char **argv)
{
    unsigned char act[10];
    int p[2], q[2], pid, i, got, st = -1, spawned[3], files[3], pp[2];
    char c;

    if (argc == 2 && !strcmp(argv[1], "idle")) {
        sleep(60);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "nap")) {
        for (i = 0; i < 3; i++)             /* each holds a few file slots too */
            if (open("/etc/passwd", O_RDONLY) < 0)
                break;
        sleep(60);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "hog"))
        return hog();

    report(getuid() == 0, "running as root");
    report(maux_pipe(p) == 0 && maux_pipe(q) == 0, "two pipes");
    act[0] = MAUX_FDACT_DUP; act[1] = 3; act[2] = (unsigned char)p[1];
    act[3] = MAUX_FDACT_DUP; act[4] = 4; act[5] = (unsigned char)q[0];
    act[6] = MAUX_FDACT_END;
    pid = start("hog", act);
    report(pid > 0, "the user's side starts");
    close(p[1]);                        /* its ends are in the child; a process has 8 fds */
    close(q[0]);
    got = read(p[0], &c, 1);
    report(got == 1 && c == 'F', "it has taken all the banks and slots it can");

    /* root, with every one of them held */
    for (i = 0; i < 3; i++)
        spawned[i] = start("idle", 0);
    report(spawned[0] > 0 && spawned[1] > 0 && spawned[2] > 0,
           "root spawns three processes (the reserve)");
    for (i = 0; i < 3; i++) {
        files[i] = open("/etc/passwd", O_RDONLY);
        if (files[i] < 0) {
            tf_puts(1, "open: errno ");
            tf_u32(1, (unsigned long)errno);
            tf_nl(1);
        }
    }
    report(files[0] >= 0 && files[1] >= 0 && files[2] >= 0,
           "root opens three files (the reserve)");
    for (i = 0; i < 3; i++) {
        if (files[i] >= 0)
            close(files[i]);
        if (spawned[i] > 0)
            kill(spawned[i], SIGKILL);
    }
    for (i = 0; i < 3; i++)
        if (spawned[i] > 0)
            wait(0);
    report(maux_pipe(pp) == 0, "with them given back root makes a pipe (two slots)");

    write(q[1], "X", 1);
    report(pid > 0 && waitpid(pid, &st, 0) == pid && ((st >> 8) & 0xFF) == 0,
           "the user's side was refused before the end and exits 0");

    tf_puts(1, "resvtest: ");
    tf_u32(1, (unsigned long)checks);
    tf_puts(1, " checks, ");
    tf_u32(1, (unsigned long)failed);
    tf_puts(1, " failed\n");
    return failed != 0;
}

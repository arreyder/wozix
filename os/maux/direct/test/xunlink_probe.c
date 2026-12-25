/* xunlink_probe.c -- HOST test helper for scripts/check-a2-3678-xunlink-sim.py
 * (A2-3678, PR #66 EVID-01). Not installed on any shipped card.
 *
 * Controlled concurrent-replacement races on the direct kernel, made
 * deterministic with a filesystem rendezvous: the parent stats the
 * operand, signals a forked child, and the child swaps the operand's
 * type (empty dir <-> regular file) before signalling done. The
 * parent then deletes through either:
 *
 *   dirfile  SDK rmdir()  -- typed SYS_XUNLINK must refuse ENOTDIR
 *                            and the replacement file must survive.
 *   filedir  SDK unlink() -- typed SYS_XUNLINK must refuse EISDIR
 *                            and the replacement dir must survive.
 *   negctl   raw MLI DESTROY ($C1) after a userland stat -- the
 *                            split lookup/delete path: the
 *                            replacement file is deleted. This is
 *                            the negative control proving the
 *                            rendezvous really swaps the type
 *                            between check and destroy.
 *
 * Prints one XP line per mode; exit 0 iff the expected outcome holds.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <maux.h>

#define D_PATH "/tmp/xp.d"
#define F_PATH "/tmp/xp.f"
#define GO_PATH "/tmp/xp.go"
#define DONE_PATH "/tmp/xp.done"

static int wait_for(const char *path)
{
    unsigned i;
    for (i = 0; i < 60000u; ++i) {
        if (access(path, F_OK) == 0)
            return 0;
    }
    return -1;
}

static int touch(const char *path, const char *data)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs(data, f);
    return fclose(f) ? -1 : 0;
}

static void cleanup(void)
{
    unlink(GO_PATH);
    unlink(DONE_PATH);
    unlink(D_PATH);
    rmdir(D_PATH);
    unlink(F_PATH);
    rmdir(F_PATH);
}

/* Child half of the rendezvous: on GO, swap the operand type. */
static void swap_child(int dir_to_file)
{
    const char *victim = dir_to_file ? D_PATH : F_PATH;
    if (wait_for(GO_PATH) != 0)
        _exit(2);
    if (dir_to_file) {
        if (rmdir(victim) != 0)
            _exit(3);
        if (touch(victim, "swapped\n") != 0)
            _exit(4);
    } else {
        if (unlink(victim) != 0)
            _exit(3);
        if (mkdir(victim, 0755) != 0)
            _exit(4);
    }
    if (touch(DONE_PATH, "done\n") != 0)
        _exit(5);
    _exit(0);
}

/* Raw MLI DESTROY ($C1): parm {1, pathptr}; path is an MLI pathname
 * (count byte + chars), the shape liba's MKPATH builds. */
static unsigned char raw_destroy(const char *path)
{
    static unsigned char mbuf[66];
    static unsigned char parm[3];
    unsigned n = (unsigned)strlen(path);
    memcpy(mbuf + 1, path, n);
    mbuf[0] = (unsigned char)n;
    parm[0] = 1;
    parm[1] = (unsigned char)(unsigned)mbuf;
    parm[2] = (unsigned)(unsigned)mbuf >> 8;
    return maux_syscall(0xC1, parm);
}

static int run_race(int dir_to_file, int negative)
{
    const char *victim = dir_to_file ? D_PATH : F_PATH;
    struct stat st;
    int pid, rc, alive_dir, alive;
    unsigned char e = 0;

    cleanup();
    if (dir_to_file) {
        if (mkdir(D_PATH, 0755) != 0) { printf("XP setup mkdir fail\n"); return 1; }
    } else {
        if (touch(F_PATH, "orig\n") != 0) { printf("XP setup touch fail\n"); return 1; }
    }
    if (stat(victim, &st) != 0) { printf("XP setup stat fail\n"); return 1; }
    pid = fork();
    if (pid < 0) { printf("XP fork fail\n"); return 1; }
    if (pid == 0)
        swap_child(dir_to_file);
    /* Parent: the userland check happens HERE, before the swap. */
    if (touch(GO_PATH, "go\n") != 0) { printf("XP go fail\n"); return 1; }
    if (wait_for(DONE_PATH) != 0) { printf("XP done timeout\n"); return 1; }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
    }
    /* The operand's type has changed under us. Delete by mode. */
    errno = 0;
    if (negative) {
        e = raw_destroy(victim);
        rc = e ? -1 : 0;
        if (rc)
            errno = EIO;
    } else if (dir_to_file) {
        rc = rmdir(victim);
    } else {
        rc = unlink(victim);
    }
    {
        struct stat st2;
        alive = (stat(victim, &st2) == 0);
        alive_dir = alive && S_ISDIR(st2.st_mode);
    }
    printf("XP mode=%s rc=%d errno=%d e=%02X alive=%d alive_dir=%d\n",
           negative ? "negctl" : (dir_to_file ? "dirfile" : "filedir"),
           rc, errno, e, alive, alive_dir);
    cleanup();
    if (negative)
        return (rc == 0 && !alive) ? 0 : 1;   /* split path deletes it */
    /* errno values are asserted numerically by the sim script
     * (guest ABI: ENOTDIR 20, EISDIR 21); this header's <errno.h>
     * branch disagrees with libmaux's, so do not compare here. */
    if (dir_to_file)
        return (rc != 0 && alive && !alive_dir) ? 0 : 1;
    return (rc != 0 && alive && alive_dir) ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        printf("XP usage\n");
        return 2;
    }
    if (strcmp(argv[1], "dirfile") == 0)
        return run_race(1, 0);
    if (strcmp(argv[1], "filedir") == 0)
        return run_race(0, 0);
    if (strcmp(argv[1], "negctl") == 0)
        return run_race(1, 1);
    printf("XP usage\n");
    return 2;
}

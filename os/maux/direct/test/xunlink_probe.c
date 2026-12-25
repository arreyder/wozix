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
 *   direct   A2-3692: syscall 37 itself, [mode, path], no SDK
 *            fallback and no userland type check. Mismatched types
 *            must fail $EC/$ED with the operand surviving, matching
 *            types must succeed, on tmpfs and on the Minix root. A
 *            kernel without the typed destroy answers $E2 and fails.
 *
 *   sdk      the SDK's unlink()/rmdir() on matching and mismatched
 *            operands, on tmpfs and on the Minix root.
 *
 * Behaviour alone cannot show which syscalls the SDK used, so every SDK
 * delete under test is bracketed by two marker calls; the simulator
 * (--sys) traces what the SDK asks of the kernel in between.
 *
 * Built a second time with -DXP_FORCE_NOSYS -Wl,--wrap=maux_syscall:
 * the SDK then sees ERR_NOSYS for syscall 37 and takes its split
 * GET_FILE_INFO + DESTROY fallback, while the probe's own raw syscall
 * 37 still reaches the kernel. That is the trace check's negative
 * control.
 *
 * Prints one XP line per case; exit 0 iff the expected outcome holds.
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

#ifdef XP_FORCE_NOSYS
unsigned char __real_maux_syscall(unsigned char call, void *parm);
unsigned char __wrap_maux_syscall(unsigned char call, void *parm)
{
    if (call == 37)
        return 0xE2;            /* ERR_NOSYS, the kernel is not asked */
    return __real_maux_syscall(call, parm);
}
#define KERNEL_SYSCALL __real_maux_syscall
#else
#define KERNEL_SYSCALL maux_syscall
#endif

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

static unsigned char xunlink(unsigned char mode, const char *path);

/* Marker calls for the trace: the names never exist, nothing is removed. */
#define MARK_BEGIN "/tmp/xp.m-"
static void mark(const char *tag)
{
    static char name[32];
    strcpy(name, MARK_BEGIN);
    strcat(name, tag);
    xunlink(1, name);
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
    if (!negative)
        mark(dir_to_file ? "race-dirfile" : "race-filedir");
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
    if (!negative) {
        int saved = errno;
        mark("end");
        errno = saved;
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

/* One SYS_XUNLINK (37): parm {mode, pathptr}. */
static unsigned char xunlink(unsigned char mode, const char *path)
{
    static unsigned char mbuf[66];
    static unsigned char parm[3];
    unsigned n = (unsigned)strlen(path);
    memcpy(mbuf + 1, path, n);
    mbuf[0] = (unsigned char)n;
    parm[0] = mode;
    parm[1] = (unsigned char)(unsigned)mbuf;
    parm[2] = (unsigned)(unsigned)mbuf >> 8;
    return KERNEL_SYSCALL(37, parm);
}

static int typed(const char *tag, const char *what, unsigned char mode,
                 const char *path, unsigned char want, int survives)
{
    struct stat st;
    unsigned char e = xunlink(mode, path);
    int alive = (stat(path, &st) == 0);
    int ok = (e == want && alive == survives);
    printf("XP direct %s %s e=%02X alive=%d %s\n", tag, what, e, alive,
           ok ? "ok" : "BAD");
    return ok ? 0 : 1;
}

/* mode 1 = XUNLINK_FILE, 2 = XUNLINK_DIR */
static int run_direct(const char *tag, const char *d, const char *f)
{
    int bad = 0;
    unlink(d);
    rmdir(d);
    unlink(f);
    rmdir(f);
    if (mkdir(d, 0755) != 0 || touch(f, "keep\n") != 0) {
        printf("XP direct %s setup fail\n", tag);
        return 1;
    }
    bad += typed(tag, "dir-on-file", 2, f, 0xEC, 1);
    bad += typed(tag, "file-on-dir", 1, d, 0xED, 1);
    bad += typed(tag, "mode-0", 0, f, 0xE1, 1);
    bad += typed(tag, "mode-3", 3, f, 0xE1, 1);
    /* A2-3705: the kernel's own tagged counts are not caller modes. */
    bad += typed(tag, "mode-81", 0x81, f, 0xE1, 1);
    bad += typed(tag, "mode-82", 0x82, d, 0xE1, 1);
    bad += typed(tag, "file-on-file", 1, f, 0x00, 0);
    bad += typed(tag, "dir-on-dir", 2, d, 0x00, 0);
    bad += typed(tag, "missing", 1, f, 0x46, 0);
    return bad;
}

/* One SDK delete between markers. isdir selects rmdir() or unlink(). */
static int sdk_op(const char *tag, const char *what, int isdir,
                  const char *path, int succeeds)
{
    static char name[24];
    struct stat st;
    int rc, alive, ok;

    strcpy(name, tag);
    strcat(name, "-");
    strcat(name, what);
    mark(name);
    rc = isdir ? rmdir(path) : unlink(path);
    mark("end");
    alive = (stat(path, &st) == 0);
    ok = succeeds ? (rc == 0 && !alive) : (rc != 0 && alive);
    printf("XP sdk %s rc=%d alive=%d %s\n", name, rc, alive,
           ok ? "ok" : "BAD");
    return ok ? 0 : 1;
}

static int run_sdk(const char *tag, const char *d, const char *f)
{
    int bad = 0;
    unlink(d);
    rmdir(d);
    unlink(f);
    rmdir(f);
    if (mkdir(d, 0755) != 0 || touch(f, "keep\n") != 0) {
        printf("XP sdk %s setup fail\n", tag);
        return 1;
    }
    bad += sdk_op(tag, "dir-on-file", 1, f, 0);
    bad += sdk_op(tag, "file-on-dir", 0, d, 0);
    bad += sdk_op(tag, "file-on-file", 0, f, 1);
    bad += sdk_op(tag, "dir-on-dir", 1, d, 1);
    return bad;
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
    if (strcmp(argv[1], "sdk") == 0) {
        int bad = run_sdk("tmpfs", "/tmp/xs.d", "/tmp/xs.f");
        bad += run_sdk("minix", "/root/xs.d", "/root/xs.f");
        printf("XP sdk bad=%d\n", bad);
        return bad ? 1 : 0;
    }
    if (strcmp(argv[1], "direct") == 0) {
        int bad = run_direct("tmpfs", "/tmp/xt.d", "/tmp/xt.f");
        bad += run_direct("minix", "/root/xm.d", "/root/xm.f");
        printf("XP direct bad=%d\n", bad);
        return bad ? 1 : 0;
    }
    printf("XP usage\n");
    return 2;
}

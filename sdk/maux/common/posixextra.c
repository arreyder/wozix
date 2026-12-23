/* Additional POSIX functions for maux C programs:
 *   fcntl, getppid, getuid/geteuid/getgid/getegid, mkstemp, realpath,
 *   popen/pclose, system. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <net.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <kstat.h>
#include "internal.h"

#ifndef F_DUPFD
#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#endif

/* O_NONBLOCK needs the direct-boot kernel (patch 0013). SYS_CRED tells that kernel from
 * the others; one built before 0013 would take the flag and still wait. */
static int can_not_wait(void)
{
    unsigned char parm[3];
    parm[0] = parm[1] = parm[2] = 0;
    return !(maux_syscall_a(SYS_CRED, parm) & 0x100);
}

#ifndef __CC65__
extern int maux_sock_nonblock(unsigned char id, int set) MAUX_WEAK;
#endif

/* F_GETFL / F_SETFL of NET_FD(id); -1 = no connections in this program */
static int sock_flags(int fd, int set)
{
#ifndef __CC65__
    if (maux_sock_nonblock)
        return maux_sock_nonblock((unsigned char)fd, set);
#endif
    (void)fd;
    (void)set;
    return -1;
}

int fcntl(int fd, int cmd, ...)
{
    va_list ap;
    int arg, n;
    if (cmd == F_SETFL || cmd == F_GETFL) {
        unsigned char sock = fd >= NET_FD_BASE;
        va_start(ap, cmd);
        arg = cmd == F_SETFL ? va_arg(ap, int) : 0;
        va_end(ap);
        n = (arg & O_NONBLOCK) != 0;
        if (sock) {
            n = sock_flags(fd, cmd == F_GETFL ? -1 : n);
            if (n < 0) {
                errno = EBADF;
                return -1;
            }
            return cmd == F_GETFL && n ? O_RDWR | O_NONBLOCK : cmd == F_GETFL ? O_RDWR : 0;
        }
        if (maux_fdstat(fd) < 0) {
            errno = EBADF;
            return -1;
        }
        if (cmd == F_GETFL)
            return maux_nb_get(fd) ? O_RDWR | O_NONBLOCK : O_RDWR;
        if (n && !can_not_wait()) {
            errno = ENOSYS;
            return -1;
        } else
            maux_nb_set(fd, n);
        return 0;
    }
    if (maux_fdstat(fd) < 0)
        return -1;
    switch (cmd) {
    case F_DUPFD:
        va_start(ap, cmd);
        arg = va_arg(ap, int);
        va_end(ap);
        if (arg < 0 || arg >= 8) {
            errno = EINVAL;
            return -1;
        }
        for (n = arg; n < 8; ++n)
            if (maux_fdstat(n) < 0)
                return dup2(fd, n);
        errno = EMFILE;
        return -1;
    case F_GETFD:
    case F_SETFD:
        return 0;
    default:
        errno = EINVAL;
        return -1;
    }
}

pid_t getppid(void)
{
    struct maux_pstat st;
    if (maux_pstat((unsigned char)getpid(), &st) == 0)
        return (pid_t)st.parent;
    return 1;
}

/* A2-893/A2-3519: the process credentials, SYS_CRED of the direct-boot
 * kernel (a byte a call: uid low, uid high, gid). There is one id for a
 * process, so the effective ids are the real ones; a set-user-ID program has
 * its owner's. Fail-closed: a failed call is never mistaken for uid/gid 0
 * (root) or a partial byte, and getuid/getgid return an invalid sentinel.
 * Any other kernel refuses the call: credentials are unavailable, not root. */
static int cred_byte(unsigned char op, unsigned char *out)
{
    unsigned char parm[3];
    unsigned r;

    parm[0] = op;
    parm[1] = parm[2] = 0;
    r = maux_syscall_a(SYS_CRED, parm);
    if (r & 0x100)
        return maux_fail((unsigned char)r);
    *out = (unsigned char)r;
    return 0;
}

int maux_getcred(uid_t *uid, gid_t *gid)
{
    unsigned char lo = 0, hi = 0, g = 0;

    if (uid && (cred_byte(0, &lo) < 0 || cred_byte(1, &hi) < 0))
        return -1;
    if (gid && cred_byte(2, &g) < 0)
        return -1;
    if (uid)
        *uid = (uid_t)(lo | (uid_t)hi << 8);
    if (gid)
        *gid = (gid_t)g;
    return 0;
}

uid_t getuid(void)
{
    uid_t uid = (uid_t)-1;
    return maux_getcred(&uid, 0) < 0 ? (uid_t)-1 : uid;
}
uid_t geteuid(void) { return getuid(); }
gid_t getgid(void)
{
    gid_t gid = (gid_t)-1;
    return maux_getcred(0, &gid) < 0 ? (gid_t)-1 : gid;
}
gid_t getegid(void) { return getgid(); }

/* root may become anyone; anyone else only who they are (EPERM) */
int setuid(uid_t uid)
{
    unsigned char parm[3], e;

    parm[0] = 3;
    parm[1] = (unsigned char)uid;
    parm[2] = (unsigned char)(uid >> 8);
    e = maux_syscall(SYS_CRED, parm);
    return e ? maux_fail(e) : 0;
}

/* A2-896: sessions. A process belongs to the session whose leader's pid it
 * carries (0 = none); spawn and fork hand it on, and it stays with a process
 * init has adopted, so a getty or login can find every process of a session
 * it ends. setsid starts a session with the caller as its leader. */
pid_t setsid(void)
{
    unsigned char parm[3];
    unsigned r;

    parm[0] = 5;
    parm[1] = parm[2] = 0;
    r = maux_syscall_a(SYS_CRED, parm);
    return r & 0x100 ? maux_fail((unsigned char)r) : (pid_t)(r & 0xFF);
}

pid_t getsid(pid_t pid)
{
    unsigned char parm[3];
    unsigned r;

    parm[0] = 6;
    parm[1] = (unsigned char)pid;
    parm[2] = 0;
    r = maux_syscall_a(SYS_CRED, parm);
    return r & 0x100 ? maux_fail((unsigned char)r) : (pid_t)(r & 0xFF);
}

int setgid(gid_t gid)
{
    unsigned char parm[3], e;

    parm[0] = 4;
    parm[1] = (unsigned char)gid;
    parm[2] = 0;
    e = maux_syscall(SYS_CRED, parm);
    return e ? maux_fail(e) : 0;
}

int mkstemp(char *tmpl)
{
    static unsigned seq;
    size_t len;
    int attempt, fd;
    unsigned v;
    char *x;
    if (!tmpl) {
        errno = EINVAL;
        return -1;
    }
    len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return -1;
    }
    x = tmpl + len - 6;
    for (attempt = 0; attempt < 64; ++attempt) {
        v = (unsigned)getpid() * 37u + (++seq) * 13u + (unsigned)attempt;
        /* ProDOS legal chars: A-Z and 0-9 */
        x[0] = (char)('A' + (v % 26)); v /= 26;
        x[1] = (char)('A' + (v % 26)); v /= 26;
        x[2] = (char)('0' + (v % 10)); v /= 10;
        x[3] = (char)('0' + ((attempt >> 2) % 10));
        x[4] = (char)('0' + ((seq) % 10));
        x[5] = (char)('0' + (attempt % 10));
        fd = open(tmpl, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0)
            return fd;
        if (errno != EEXIST)
            return -1;
    }
    errno = EEXIST;
    return -1;
}

char *mkdtemp(char *tmpl)
{
    static unsigned char dseq;
    size_t len;
    unsigned attempt, v;
    char *x;
    if (!tmpl) {
        errno = EINVAL;
        return 0;
    }
    len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return 0;
    }
    x = tmpl + len - 6;
    for (attempt = 0; attempt < 64; ++attempt) {
        v = (unsigned)getpid() * 41u + (++dseq) * 17u + (unsigned)attempt;
        x[0] = (char)('A' + (v % 26)); v /= 26;
        x[1] = (char)('A' + (v % 26)); v /= 26;
        x[2] = (char)('0' + (v % 10)); v /= 10;
        x[3] = (char)('0' + ((attempt >> 2) % 10));
        x[4] = (char)('0' + ((dseq) % 10));
        x[5] = (char)('0' + (attempt % 10));
        if (mkdir(tmpl, 0700) == 0)
            return tmpl;
        if (errno != EEXIST)
            return 0;
    }
    errno = EEXIST;
    return 0;
}

int creat(const char *path, mode_t mode)
{
    return open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
}

int faccessat(int dirfd, const char *name, int mode, int flags)
{
    (void)flags;
    if (!name) {
        errno = EINVAL;
        return -1;
    }
    if (dirfd == AT_FDCWD || name[0] == '/')
        return access(name, mode);
    errno = ENOSYS;
    return -1;
}

char *realpath(const char *path, char *resolved)
{
    unsigned char tmp[65];
    struct stat st;
    unsigned char e;
    if (!path || !*path) {
        errno = ENOENT;
        return 0;
    }
    if (stat(path, &st) < 0)
        return 0;
    /* Force dot resolution so relative paths become absolute against prefix */
    if (path[0] == '/') {
        e = maux_mkpath(tmp, path);
    } else {
        char full[65];
        if (!getcwd(full, sizeof full))
            return 0;
        if (strlen(full) + strlen(path) + 2 > sizeof full) {
            errno = ENAMETOOLONG;
            return 0;
        }
        if (full[strlen(full) - 1] != '/')
            strcat(full, "/");
        strcat(full, path);
        e = maux_mkpath(tmp, full);
    }
    if (e) {
        maux_fail(e);
        return 0;
    }
    if (!resolved) {
        resolved = malloc((size_t)tmp[0] + 1);
        if (!resolved) {
            errno = ENOMEM;
            return 0;
        }
    }
    memcpy(resolved, tmp + 1, tmp[0]);
    resolved[tmp[0]] = 0;
    return resolved;
}

static const char *find_shell(void)
{
    struct stat st;
    if (stat("/bin/msh", &st) == 0)
        return "/bin/msh";
    return "/bin/sh";
}

int system(const char *cmd)
{
    char *av[4];
    int pid, st = 0;
    const char *sh;
    if (!cmd)
        return 1;
    sh = find_shell();
    av[0] = (char *)sh;
    av[1] = (char *)"-c";
    av[2] = (char *)cmd;
    av[3] = 0;
    pid = maux_spawn(sh, av, 0, environ);
    if (pid < 0)
        return -1;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return -1;
    return st;
}

#ifndef __CC65__
FILE *fdopen(int fd, const char *mode)
{
    FILE *fp;
    if (fd < 0 || fd > 7 || maux_fdstat(fd) < 0) {
        errno = EBADF;
        return 0;
    }
    if (!mode || !*mode) {
        errno = EINVAL;
        return 0;
    }
    maux_fdopen_fd = (signed char)fd;
    fp = fopen("/dev/fd", mode);
    maux_fdopen_fd = -1;
    return fp;
}

/* fileno() lives in its own archive module (sdk/maux/common/fileno.c) so
 * callers of fileno() do not transitively pull fdopen/popen -> stdio-full. */

#define POPEN_MAX 4
static struct {
    FILE *fp;
    int pid;
} popen_tab[POPEN_MAX];

FILE *popen(const char *cmd, const char *mode)
{
    int fds[2], is_read, pid, i;
    unsigned char act[10];
    char *av[4];
    const char *sh;
    FILE *fp;

    if (!cmd || !mode || (mode[0] != 'r' && mode[0] != 'w')) {
        errno = EINVAL;
        return 0;
    }
    is_read = (mode[0] == 'r');
    for (i = 0; i < POPEN_MAX && popen_tab[i].fp; ++i)
        ;
    if (i == POPEN_MAX) {
        errno = EMFILE;
        return 0;
    }
    if (pipe(fds) < 0)
        return 0;
    if (is_read) {
        act[0] = MAUX_FDACT_DUP;   act[1] = 1; act[2] = (unsigned char)fds[1];
        act[3] = MAUX_FDACT_CLOSE; act[4] = (unsigned char)fds[0]; act[5] = 0;
        act[6] = MAUX_FDACT_CLOSE; act[7] = (unsigned char)fds[1]; act[8] = 0;
    } else {
        act[0] = MAUX_FDACT_DUP;   act[1] = 0; act[2] = (unsigned char)fds[0];
        act[3] = MAUX_FDACT_CLOSE; act[4] = (unsigned char)fds[0]; act[5] = 0;
        act[6] = MAUX_FDACT_CLOSE; act[7] = (unsigned char)fds[1]; act[8] = 0;
    }
    act[9] = MAUX_FDACT_END;
    sh = find_shell();
    av[0] = (char *)sh;
    av[1] = (char *)"-c";
    av[2] = (char *)cmd;
    av[3] = 0;
    pid = maux_spawn(sh, av, act, environ);
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return 0;
    }
    if (is_read) {
        close(fds[1]);
        fp = fdopen(fds[0], "r");
        if (!fp) {
            close(fds[0]);
            waitpid(pid, 0, 0);
            return 0;
        }
    } else {
        close(fds[0]);
        fp = fdopen(fds[1], "w");
        if (!fp) {
            close(fds[1]);
            waitpid(pid, 0, 0);
            return 0;
        }
    }
    popen_tab[i].fp = fp;
    popen_tab[i].pid = pid;
    return fp;
}

int pclose(FILE *fp)
{
    int i, pid, st = 0;
    for (i = 0; i < POPEN_MAX; ++i)
        if (popen_tab[i].fp == fp)
            break;
    if (i == POPEN_MAX) {
        errno = EBADF;
        return -1;
    }
    pid = popen_tab[i].pid;
    popen_tab[i].fp = 0;
    popen_tab[i].pid = 0;
    fclose(fp);
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return -1;
    return st;
}
#endif

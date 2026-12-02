/* POSIX process calls for maux programs, built on maux's own: fork (a
 * whole-bank copy), spawn, waitjob, kill, signal and sigpend.
 *
 * maux has no exec(). execve() here SPAWNS the program as a child with the
 * caller's open fds and environment, waits for it, and exits with its
 * status; the caller's bank stays allocated (but idle) until then and the
 * program runs under a new pid. sdk/maux/POSIX.md lists what that changes. */
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include "internal.h"

extern char **environ;

pid_t getpid(void)
{
    return BANK_ID;
}

pid_t fork(void)
{
    unsigned r = maux_syscall_a(SYS_FORK, (void *)0xFFFF);
    if (r & 0x100)
        return maux_fail((unsigned char)r);
    return r & 0xFF;
}

void _exit(int status)
{
    static unsigned char st;
    st = (unsigned char)status;
    maux_syscall(2, &st);           /* SYS_EXIT */
    for (;;)
        ;
}

/* ---- wait ---------------------------------------------------------------
 * waitjob() reaps any child. waitpid(pid) for a specific pid keeps the
 * statuses of other children it reaps on the way, for later calls. */
#define STASH 8
static struct { unsigned char pid; int status; } stash[STASH];

static int encode(const unsigned char *k)
{
    if (k[0] == 0)                  /* WJ_EXITED */
        return k[1] << 8;
    if (k[0] == 1)                  /* WJ_SIGNALED */
        return k[1] & 0x7F;
    return (SIGTSTP << 8) | 0x7F;   /* WJ_STOPPED */
}

pid_t waitpid(pid_t pid, int *status, int options)
{
    unsigned char kind[2], parm[3], i;
    unsigned r;
    int st;
    for (i = 0; i < STASH; ++i)
        if (stash[i].pid && (pid <= 0 || stash[i].pid == pid)) {
            r = stash[i].pid;
            if (status)
                *status = stash[i].status;
            stash[i].pid = 0;
            return r;
        }
    for (;;) {
        parm[0] = (unsigned char)(unsigned)kind;
        parm[1] = (unsigned)kind >> 8;
        parm[2] = (options & WNOHANG ? 1 : 0) | (options & WUNTRACED ? 2 : 0);
        r = maux_syscall_a(SYS_WAITJOB, parm);
        if (r & 0x100)
            return maux_fail((unsigned char)r);
        r &= 0xFF;
        if (r == 0)
            return 0;               /* WNOHANG, nothing ready */
        st = encode(kind);
        if (pid <= 0 || (pid_t)r == pid || kind[0] == 2) {
            if (status)
                *status = st;
            return r;
        }
        for (i = 0; i < STASH && stash[i].pid; ++i)
            ;
        if (i < STASH) {
            stash[i].pid = (unsigned char)r;
            stash[i].status = st;
        }                           /* else: dropped, like an unwaited zombie */
    }
}

pid_t wait(int *status)
{
    return waitpid(-1, status, 0);
}

/* ---- exec -------------------------------------------------------------- */
int execve(const char *path, char *const argv[], char *const envp[])
{
    unsigned char act[3 * 8 + 1], *a = act;
    int fd, pid, st;
    for (fd = 3; fd < 8; ++fd)      /* fds 0-2 are passed anyway */
        if (maux_fdstat(fd) >= 0) {
            *a++ = MAUX_FDACT_DUP;
            *a++ = (unsigned char)fd;
            *a++ = (unsigned char)fd;
        }
    *a = MAUX_FDACT_END;
    errno = 0;
    if ((pid = maux_spawn(path, argv, act, (char *const *)envp)) < 0)
        return -1;
    for (fd = 3; fd < 8; ++fd)      /* the child holds them now */
        close(fd);
    while (waitpid(pid, &st, 0) != pid)
        if (errno == ECHILD)
            _exit(127);
    if (WIFSIGNALED(st))
        _exit(0x80 | WTERMSIG(st)); /* maux's own "killed by signal" status */
    _exit(WEXITSTATUS(st));
    return -1;
}

int execv(const char *path, char *const argv[])
{
    return execve(path, argv, environ);
}

int execvp(const char *file, char *const argv[])
{
    const char *p, *e;
    char buf[65];
    unsigned n;
    int saved = ENOENT;
    if (strchr(file, '/'))
        return execv(file, argv);
    if ((p = getenv("PATH")) == 0 || !*p)
        p = "/bin";
    for (;; p = e + 1) {
        if ((e = strchr(p, ':')) == 0)
            e = p + strlen(p);
        n = e - p;
        if (n + strlen(file) + 2 <= sizeof buf) {
            memcpy(buf, p, n);
            if (n && buf[n - 1] != '/')
                buf[n++] = '/';
            strcpy(buf + n, file);
            execv(buf, argv);
            if (errno != ENOENT)
                saved = errno;
        }
        if (!*e)
            break;
    }
    errno = saved;
    return -1;
}

static int execl_common(int search, const char *path, const char *arg0, va_list ap)
{
    char *argv[16];
    unsigned char n = 0;
    const char *a = arg0;
    while (a && n < 15) {
        argv[n++] = (char *)a;
        a = va_arg(ap, const char *);
    }
    if (a) {
        errno = E2BIG;
        return -1;
    }
    argv[n] = 0;
    return search ? execvp(path, argv) : execv(path, argv);
}

int execl(const char *path, const char *arg0, ...)
{
    va_list ap;
    int r;
    va_start(ap, arg0);
    r = execl_common(0, path, arg0, ap);
    va_end(ap);
    return r;
}

int execlp(const char *file, const char *arg0, ...)
{
    va_list ap;
    int r;
    va_start(ap, arg0);
    r = execl_common(1, file, arg0, ap);
    va_end(ap);
    return r;
}

/* ---- signals ------------------------------------------------------------ */
static __sigfunc handlers[NSIG];

int kill(pid_t pid, int sig)
{
    unsigned char p[2];
    unsigned r;
    if (sig < 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    if (pid <= 0 || pid > 255) {
        errno = ESRCH;
        return -1;
    }
    p[0] = (unsigned char)pid;
    p[1] = (unsigned char)sig;
    r = maux_syscall_a(SYS_KILL, p);
    if (r & 0x100) {
        maux_fail((unsigned char)r);
        if ((unsigned char)r == MAUX_ERR_INVAL)
            errno = ESRCH;
        return -1;
    }
    return 0;
}

__sigfunc signal(int sig, __sigfunc func)
{
    unsigned char p[2];
    unsigned r;
    __sigfunc old;
    if (sig <= 0 || sig >= NSIG || sig == SIGKILL) {
        errno = EINVAL;
        return SIG_ERR;
    }
    p[0] = (unsigned char)sig;
    p[1] = func == SIG_DFL ? 0 : func == SIG_IGN ? 1 : 2;
    r = maux_syscall_a(SYS_SIGNAL, p);
    if (r & 0x100) {
        maux_fail((unsigned char)r);
        return SIG_ERR;
    }
    if (p[1] == 2)
        maux_intr_hook = (void (*)(void))maux_sigdispatch;
    old = (r & 0xFF) == 0 ? SIG_DFL : (r & 0xFF) == 1 ? SIG_IGN : handlers[sig];
    handlers[sig] = func;
    return old;
}

int maux_sigpending(void)
{
    return maux_syscall_a(SYS_SIGPEND, 0) & 0xFF;
}

int maux_sigdispatch(void)
{
    int sig, n = 0;
    while ((sig = maux_sigpending()) != 0) {
        __sigfunc f = handlers[sig];
        if (f != SIG_DFL && f != SIG_IGN) {
            f(sig);
            ++n;
        }
    }
    return n;
}

int raise(int sig)
{
    __sigfunc f;
    if (sig <= 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    f = handlers[sig];
    if (f == SIG_IGN)
        return 0;
    if (f != SIG_DFL) {             /* synchronous, as ISO C says */
        f(sig);
        return 0;
    }
    return kill(getpid(), sig);
}

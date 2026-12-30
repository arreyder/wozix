/* Process calls for maux programs: spawn, wait, pipe, dup2 (maux
 * inc/sc.proc.equ; docs/SYSCALL.md items 9, 10, 13 and 13c). Their
 * parameter blocks are maux's own fixed shapes, with no param_count. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"

#define SYS_SPAWN 1
#define SYS_WAIT  3
#define SYS_PIPE  4
#define SYS_DUP2  9

#define fail maux_fail

/* maux_syscall_a: low byte = A after the call, bit 8 = carry (error). */
static int result(unsigned r)
{
    if (r & 0x100)
        return fail((unsigned char)r);
    return r & 0xFF;
}

/* Bytes needed for a NULL-terminated vector's strings and pointers. */
static unsigned vecsize(char *const v[], unsigned char *count)
{
    unsigned n = 0;
    unsigned char c = 0;
    if (v)
        for (; v[c]; ++c)
            n += strlen(v[c]) + 1;
    *count = c;
    return n + 2 * (c + 1);
}

/* Copy s as maux text (bit 7 set, NUL kept); returns the next free byte. */
static char *hicopy(char *dst, const char *s)
{
    do
        *dst++ = *s ? (char)(*s | 0x80) : 0;
    while (*s++);
    return dst;
}

/* Lay out a vector at p: pointer array, then strings. */
static char *putvec(char *p, char *const v[], unsigned char count, char ***out)
{
    char **ptrs = (char **)p;
    unsigned char i;
    p += 2 * (count + 1);
    for (i = 0; i < count; ++i) {
        ptrs[i] = p;
        p = hicopy(p, v[i]);
    }
    ptrs[count] = 0;
    *out = ptrs;
    return p;
}

/* Sizing and filling are separate so maux_spawn() and maux_spawn_buf() each
 * walk the vectors once: sizing twice grew msh by 204 B of heap. */
unsigned maux_spawn_need(const char *path, char *const argv[],
                         char *const envp[], unsigned char *argc,
                         unsigned char *envc)
{
    return strlen(path) + 1 + vecsize(argv, argc) + vecsize(envp, envc);
}

/* buf holds at least the maux_spawn_need() bytes for these vectors. */
int maux_spawn_fill(char *buf, const char *path, char *const argv[],
                    const unsigned char *fdact, char *const envp[],
                    unsigned char argc, unsigned char envc)
{
    char *p;
    char **av, **ev = 0;
    void *parm[4];

    p = hicopy(buf, path);
    p = putvec(p, argv, argc, &av);
    if (envp)
        putvec(p, envp, envc, &ev);
    parm[0] = buf;
    parm[1] = av;
    parm[2] = (void *)fdact;
    parm[3] = ev;
    return result(maux_syscall_a(SYS_SPAWN, parm));
}

/* A2-3525: spawn using caller-provided static scratch (no malloc/free in
 * bounded daemons such as inetd). */
int maux_spawn_buf(const char *path, char *const argv[], const unsigned char *fdact,
                   char *const envp[], char *buf, unsigned cap)
{
    unsigned char argc, envc;
    unsigned need = maux_spawn_need(path, argv, envp, &argc, &envc);
    if (!buf || cap < need)
        return fail(MAUX_ERR_NOMEM);
    return maux_spawn_fill(buf, path, argv, fdact, envp, argc, envc);
}

int maux_wait(unsigned char *status)
{
    unsigned char st = 0;
    void *parm[1];
    int pid;
    parm[0] = &st;
    pid = result(maux_syscall_a(SYS_WAIT, parm));
    if (pid >= 0 && status)
        *status = st;
    return pid;
}

int maux_pipe(int fds[2])
{
    unsigned char out[2];
    void *parm[1];
    parm[0] = out;
    if (result(maux_syscall_a(SYS_PIPE, parm)) < 0)
        return -1;
    fds[0] = out[0];
    fds[1] = out[1];
    maux_nb_set(out[0], 0);
    maux_nb_set(out[1], 0);
    return 0;
}

int maux_dup2(int oldfd, int newfd)
{
    unsigned char parm[2];
    int r;
    if (oldfd < 0 || oldfd > 7 || newfd < 0 || newfd > 7) {
        errno = EBADF;
        return -1;
    }
    parm[0] = (unsigned char)oldfd;
    parm[1] = (unsigned char)newfd;
    r = result(maux_syscall_a(SYS_DUP2, parm));
    if (r >= 0) {
        maux_rw_reset(newfd);
        maux_nb_set(newfd, maux_nb_get(oldfd));     /* the flag follows the file (A2-961) */
    }
    return r;
}

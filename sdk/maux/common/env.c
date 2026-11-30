/* Environment and argv termination for maux programs (maux docs/SYSCALL.md
 * item 13c). Called once from startup, after argv's strings have had bit 7
 * cleared:
 *
 *   $0200 argc | $0201 argv[argc] | envc | envp[envc] | $0300 strings
 *
 * argv is not NULL-terminated in that layout (argv[argc] overlaps envc and
 * envp[0]), so the envp pointers are copied out first and then argv[argc]
 * is set to NULL. */
#include <string.h>
#include "../include/maux.h"

#define ARGC (*(unsigned char *)0x0200)
#define ARGV ((char **)0x0201)

static char *envtab[MAUX_ENV_MAX];
char **maux_environ = envtab;
char **environ = envtab;           /* POSIX name; cc65 putenv may move _environ later */

#ifdef __CC65__
/* cc65's getenv/putenv work on these (libsrc/common/_environ.s). */
extern char **_environ;
extern unsigned char _envcount, _envsize;
#endif

void maux_envinit(void)
{
    unsigned char argc = ARGC;
    unsigned char *blk = (unsigned char *)ARGV + 2 * argc;
    char **src = (char **)(blk + 1);
    unsigned char n = *blk, i;
    unsigned char *s;

    if (n > MAUX_ENV_MAX - 1)
        n = MAUX_ENV_MAX - 1;
    for (i = 0; i < n; ++i) {
        envtab[i] = src[i];
        for (s = (unsigned char *)src[i]; *s; ++s)
            *s &= 0x7F;
    }
    envtab[n] = 0;
    ARGV[argc] = 0;
#ifdef __CC65__
    _environ = envtab;
    _envcount = n;
    _envsize = MAUX_ENV_MAX;
#endif
}

#ifndef __CC65__
/* The LLVM-MOS common libc only has a weak stub. */
char *getenv(const char *name)
{
    size_t len = strlen(name);
    char **e;
    for (e = maux_environ; *e; ++e)
        if (!strncmp(*e, name, len) && (*e)[len] == '=')
            return *e + len + 1;
    return 0;
}
#endif

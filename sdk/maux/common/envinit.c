/* Startup environment initialization and argv termination for maux programs.
 * Kept in its own translation unit without malloc/free so startup (mainargs.s
 * and crt0.S) does not pull setenv()/unsetenv()/malloc()/free() into programs
 * that never modify the environment. */
#include "internal.h"

#define ARGC (*(unsigned char *)0x0200)
#define ARGV ((char **)0x0201)

char *maux_envtab[MAUX_ENV_MAX];
unsigned char maux_envowned[MAUX_ENV_MAX];
unsigned char maux_envcount;
char **maux_environ = maux_envtab;
char **environ = maux_envtab;

#ifdef __CC65__
extern char **_environ;
extern unsigned char _envcount, _envsize;

void maux_env_sync_cc65(void)
{
    _environ = maux_envtab;
    _envcount = maux_envcount;
    _envsize = MAUX_ENV_MAX;
}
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
        maux_envtab[i] = src[i];
        maux_envowned[i] = 0;
        for (s = (unsigned char *)src[i]; *s; ++s)
            *s &= 0x7F;
    }
    maux_envtab[n] = 0;
    maux_envcount = n;
    ARGV[argc] = 0;
    maux_env_sync_cc65();
}

/* Environment and argv termination for maux programs (maux docs/SYSCALL.md
 * item 13c). Called once from startup, after argv's strings have had bit 7
 * cleared:
 *
 *   $0200 argc | $0201 argv[argc] | envc | envp[envc] | $0300 strings
 *
 * argv is not NULL-terminated in that layout (argv[argc] overlaps envc and
 * envp[0]), so the envp pointers are copied out first and then argv[argc]
 * is set to NULL. Provides getenv, putenv, setenv, unsetenv for both
 * toolchains. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "../include/maux.h"

#define ARGC (*(unsigned char *)0x0200)
#define ARGV ((char **)0x0201)

static char *envtab[MAUX_ENV_MAX];
static unsigned char envowned[MAUX_ENV_MAX];
char **maux_environ = envtab;
char **environ = envtab;

#ifdef __CC65__
extern char **_environ;
extern unsigned char _envcount, _envsize;
#endif

static unsigned char envcount;

static void sync_cc65(void)
{
#ifdef __CC65__
    _environ = envtab;
    _envcount = envcount;
    _envsize = MAUX_ENV_MAX;
#endif
}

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
        envowned[i] = 0;
        for (s = (unsigned char *)src[i]; *s; ++s)
            *s &= 0x7F;
    }
    envtab[n] = 0;
    envcount = n;
    ARGV[argc] = 0;
    sync_cc65();
}

static int find_env(const char *name, size_t len)
{
    unsigned char i;
    for (i = 0; i < envcount; ++i)
        if (!strncmp(envtab[i], name, len) && envtab[i][len] == '=')
            return (int)i;
    return -1;
}

#ifndef __CC65__
char *getenv(const char *name)
{
    size_t len;
    int idx;
    if (!name || !*name)
        return 0;
    len = strlen(name);
    idx = find_env(name, len);
    return idx >= 0 ? envtab[idx] + len + 1 : 0;
}

int putenv(char *s)
{
    char *eq;
    size_t len;
    int idx;
    if (!s || (eq = strchr(s, '=')) == 0 || eq == s) {
        errno = EINVAL;
        return -1;
    }
    len = (size_t)(eq - s);
    idx = find_env(s, len);
    if (idx >= 0) {
        if (envowned[idx])
            free(envtab[idx]);
        envtab[idx] = s;
        envowned[idx] = 0;
        return 0;
    }
    if (envcount >= MAUX_ENV_MAX - 1) {
        errno = ENOMEM;
        return -1;
    }
    envtab[envcount] = s;
    envowned[envcount] = 0;
    envtab[++envcount] = 0;
    return 0;
}
#endif

int setenv(const char *name, const char *val, int overwrite)
{
    size_t nlen, vlen;
    int idx;
    char *buf;
    if (!name || !*name || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    nlen = strlen(name);
    idx = find_env(name, nlen);
    if (idx >= 0 && !overwrite)
        return 0;
    if (!val)
        val = "";
    vlen = strlen(val);
    buf = malloc(nlen + vlen + 2);
    if (!buf) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(buf, name, nlen);
    buf[nlen] = '=';
    memcpy(buf + nlen + 1, val, vlen + 1);
    if (idx >= 0) {
        if (envowned[idx])
            free(envtab[idx]);
        envtab[idx] = buf;
        envowned[idx] = 1;
    } else {
        if (envcount >= MAUX_ENV_MAX - 1) {
            free(buf);
            errno = ENOMEM;
            return -1;
        }
        envtab[envcount] = buf;
        envowned[envcount] = 1;
        envtab[++envcount] = 0;
    }
    sync_cc65();
    return 0;
}

int unsetenv(const char *name)
{
    size_t nlen;
    int idx;
    unsigned char i;
    if (!name || !*name || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    nlen = strlen(name);
    idx = find_env(name, nlen);
    if (idx < 0)
        return 0;
    if (envowned[idx])
        free(envtab[idx]);
    for (i = (unsigned char)idx; i < envcount; ++i) {
        envtab[i] = envtab[i + 1];
        envowned[i] = envowned[i + 1];
    }
    --envcount;
    sync_cc65();
    return 0;
}

/* Environment lookup and mutation for maux programs (getenv, putenv,
 * setenv, unsetenv). Startup initialization lives in envinit.c so programs
 * that never modify the environment avoid pulling malloc()/free(). */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"

#define envtab    maux_envtab
#define envowned  maux_envowned
#define envcount  maux_envcount
#define sync_cc65 maux_env_sync_cc65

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

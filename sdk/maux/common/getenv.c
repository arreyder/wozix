/* getenv() in its own archive object (A2-3525) so read-only environment
 * callers do not extract env.o's setenv/putenv malloc/free references. */
#include <string.h>
#include "internal.h"

#define envtab    maux_envtab
#define envcount  maux_envcount

#ifndef __CC65__
char *getenv(const char *name)
{
    size_t len;
    unsigned char i;
    if (!name || !*name)
        return 0;
    len = strlen(name);
    for (i = 0; i < envcount; ++i)
        if (!strncmp(envtab[i], name, len) && envtab[i][len] == '=')
            return envtab[i] + len + 1;
    return 0;
}
#endif

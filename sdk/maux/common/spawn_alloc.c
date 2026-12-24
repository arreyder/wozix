/* malloc-backed maux_spawn() kept out of proc.o so bounded daemons that
 * call maux_spawn_buf() with static scratch link no allocator (A2-3525). */
#include <stdlib.h>
#include "internal.h"

int maux_spawn(const char *path, char *const argv[], const unsigned char *fdact,
               char *const envp[])
{
    unsigned char argc, envc;
    unsigned need = maux_spawn_need(path, argv, envp, &argc, &envc);
    char *buf;
    int r;
    if ((buf = malloc(need)) == 0)
        /* MAUX_ERR_NOMEM (0xE0) maps to ENOMEM in maux_fail(), matching
         * the old proc.c `#define fail maux_fail` path (A2-3525). */
        return maux_fail(MAUX_ERR_NOMEM);
    r = maux_spawn_fill(buf, path, argv, fdact, envp, argc, envc);
    free(buf);
    return r;
}

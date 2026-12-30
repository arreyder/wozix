/* host_tmpdir.h -- A2-1698: HOST tests put scratch files under $TMPDIR
 * (default /tmp), so a full /tmp volume does not fail them.  HOST only:
 * never included by a guest build. */
#ifndef A2_HOST_TMPDIR_H
#define A2_HOST_TMPDIR_H
#include <stdlib.h>
static inline const char *host_tmpdir(void)
{
    const char *t = getenv("TMPDIR");
    return (t && *t) ? t : "/tmp";
}
#endif

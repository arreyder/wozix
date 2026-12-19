/* A2-961: the state O_NONBLOCK and poll() share with the rest of the SDK. Kept apart, and
 * tiny, so that read() and write() can look without linking anything else. */
#include "internal.h"

/* bit n: descriptor n has O_NONBLOCK. rw.c and maux.s set bit 15 of the count for it, which
 * the direct-boot kernel reads as "do not wait" (patch 0013). The state is this program's: it
 * follows dup, and a spawned program starts without it. */
unsigned char maux_nbmask;

static const unsigned char bit[8] = {1, 2, 4, 8, 16, 32, 64, 128};

void maux_nb_set(int fd, int on)
{
    if ((unsigned)fd >= 8u)
        return;
    if (on)
        maux_nbmask |= bit[fd];
    else
        maux_nbmask &= (unsigned char)~bit[fd];
}

int maux_nb_get(int fd)
{
    return (unsigned)fd < 8u && (maux_nbmask & bit[fd]) != 0;
}

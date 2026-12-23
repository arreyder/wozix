/* vroot_badpath.c -- HOST test helper for scripts/check-mount-vroot-sim.py.
 *
 * Calls SYS_VROOT op 1 (MOUNT) and op 2 (UMOUNT) with an MLI path whose
 * length byte is 65.  The direct kernel's PCPY_MLI_RAW rejects lengths
 * >= 65 before raising K_NOSWITCH or calling Bank 59, returning
 * ERR_INVAL ($E1); the caller must remain healthy with its stack and
 * the mount table intact.  Not installed on any shipped card. */
#include <stdio.h>
#include <maux.h>

#define SYS_VROOT 25

static unsigned char badpath[65];
static unsigned char mp[4];

static unsigned char vroot_bad(unsigned char op, unsigned char unit)
{
    mp[0] = op;
    mp[1] = (unsigned char)(unsigned)badpath;
    mp[2] = (unsigned)(unsigned)badpath >> 8;
    mp[3] = unit;
    return maux_syscall(SYS_VROOT, mp);
}

int main(void)
{
    unsigned char e1, e2;
    unsigned i;

    badpath[0] = 65;
    badpath[1] = '/';
    for (i = 2; i < sizeof badpath; ++i)
        badpath[i] = 'a';
    e1 = vroot_bad(1, 2);       /* MOUNT with an over-long path */
    e2 = vroot_bad(2, 0);       /* UMOUNT with an over-long path */
    printf("VROOTBAD e1=%02X e2=%02X\n", e1, e2);
    return (e1 == 0xE1 && e2 == 0xE1) ? 0 : 1;
}

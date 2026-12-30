/* Readiness polling for maux fds 0-7 with optional 32-bit 60 Hz tick
 * deadline (SYS_POLL, call 30, apple2-lab local patch 0010, procpoll.s).
 * Shared by cc65 and LLVM-MOS; preserves kernel syscall 30 semantics. */
#include "internal.h"

int maux_poll(unsigned char mask, unsigned long deadline)
{
    unsigned char p[5];
    unsigned r;
    p[0] = mask;
    p[1] = (unsigned char)deadline;
    p[2] = (unsigned char)(deadline >> 8);
    p[3] = (unsigned char)(deadline >> 16);
    p[4] = (unsigned char)(deadline >> 24);
    r = maux_syscall_a(SYS_POLL, p);
    if (r & 0x100u)
        return maux_fail((unsigned char)r);
    return (int)(r & 0xFFu);
}

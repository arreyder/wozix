/* Tiny process identity and immediate exit wrappers separated from
 * posixproc.c so getpid()/_exit() callers (e.g. bsort) do not pull
 * fork/waitpid/exec/kill/signal/system/env into cc65 binaries. */
#include <stddef.h>
#include <unistd.h>
#include "internal.h"

pid_t getpid(void)
{
    return BANK_ID;
}

void _exit(int status)
{
    static unsigned char st;
    st = (unsigned char)status;
    maux_syscall(2, &st);           /* SYS_EXIT */
    for (;;)
        ;
}

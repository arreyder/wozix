/* mkmark -- write one profiling mark to $037C and exit (A2-947 fixture).
 *
 *   mkmark <n>        n = 1..255 (0 clears; the harness ignores 0)
 *
 * This is a *profiling fixture*, not a shipped tool: it is built here, staged
 * onto a scratch copy of the workstation card by scripts/test-a2947-mame.sh,
 * and used only to open and close the a2prof mark windows
 * (A2_PROFILE_START=mark:N / A2_PROFILE_STOP=mark:M).  It exists because the
 * card's `poke` refuses main memory (apps/maux/mem_core.h: only $0400-$07FF
 * is writable), so no shipped tool can drop a mark from an msh script, and
 * because a2prof's windows need a write the *guest* controls -- a frame- or
 * entry-triggered capture cannot bracket "one lsx" or "one stat".
 *
 * The mark byte is the one the harness watches (A2_MARK, default $037C); a
 * user process reaches it directly, the same way apps/maux/ntperf.c and
 * apps/maux/ctcp.c do for their own windows.  Cost: a libc-free 20-odd
 * instructions, always outside the window it opens or closes.
 *
 * Build (no MAME, no card rebuild):
 *   MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz -o build/prof/mkmark.bin \
 *       tests/prof/mkmark.c
 */
#include <stdlib.h>

static volatile unsigned char *const mark = (volatile unsigned char *)0x037c;

int main(int argc, char **argv)
{
    long n;

    if (argc != 2)
        return 2;
    n = atoi(argv[1]);
    if (n < 0 || n > 255)
        return 2;
    *mark = (unsigned char)n;
    return 0;
}

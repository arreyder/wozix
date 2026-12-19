/* offload.c -- the global WOZIX_NO_OFFLOAD switch (A2-1645); see offload.h.
 *
 * Pure getenv(): no boot state, so a shell assignment in front of one
 * command (`WOZIX_NO_OFFLOAD=1 time sha256sum big`) turns the card path off
 * for exactly that command's tree.  Callers treat 0 as "use the 65C02
 * fallback", which every card path already has.
 */
#include <stdlib.h>
#include <offload.h>

static int is_exact(const char *v, char digit)
{
    return v && v[0] == digit && v[1] == '\0';
}

int maux_offload_enabled(void)
{
    if (is_exact(getenv("WOZIX_NO_OFFLOAD"), '1'))
        return 0;
    if (is_exact(getenv("WOZIX_OFFLOAD"), '0'))
        return 0;
    return 1;
}

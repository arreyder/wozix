/* offload.h -- the global WOZIX_NO_OFFLOAD switch (A2-1645).
 *
 * Coprocessor callers ask this before touching a card.  It returns 0 when
 * the operator disabled hardware offload for this process tree and 1
 * otherwise:
 *
 *   WOZIX_NO_OFFLOAD=1   off
 *   WOZIX_OFFLOAD=0      off
 *   anything else        on
 *
 * Values are exact: only "1" for WOZIX_NO_OFFLOAD and only "0" for
 * WOZIX_OFFLOAD disable offload.  The switch is read with getenv() on every
 * call, so `WOZIX_NO_OFFLOAD=1 time cmd` and a child that exports it before
 * spawn are both seen without any boot-time state.  Callers treat 0 as "use
 * the 65C02 fallback", which every card path already has.
 */
#ifndef MAUX_OFFLOAD_H
#define MAUX_OFFLOAD_H

int maux_offload_enabled(void);

#endif

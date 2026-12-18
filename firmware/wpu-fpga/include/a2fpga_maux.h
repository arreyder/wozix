/*
 * a2fpga_maux.h — maux userland transport for the portable A2FPGA SDK
 * (A2-1679).  See the softswitch rule in a2fpga_sdk.h.
 *
 * A maux user process runs in AUX RAM: RAMRD/RAMWRT are 1 at entry, so its
 * code and data live in the selected aux bank.  The SDK's software path
 * toggles those softswitches for its data accesses; from a process whose
 * code is in $0200-$BFFF a toggle to MAIN would also redirect the CPU's
 * instruction fetch, and the tool would execute garbage.  This helper
 * supplies the transport that keeps the process's own mapping (the
 * RAMRD/RAMWRT writes are dropped) and libc's getenv, so any Wozix
 * userland caller can use a2f_sdk_* safely and still honors
 * WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 (a2f_sdk_init reads it).
 */
#ifndef A2FPGA_MAUX_H
#define A2FPGA_MAUX_H

#include "a2fpga_sdk.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fill `io` with the maux userland transport (ctx, read, write, getenv).
 * `io` is owned by the caller and must outlive the a2f_sdk_t that points
 * at it. */
void a2f_maux_io_init(a2f_sdk_io_t *io);

/* a2f_maux_io_init + a2f_sdk_init.  Returns a2f_sdk_init's 0/-1. */
int a2f_maux_sdk_init(a2f_sdk_t *s, a2f_sdk_io_t *io);

/* Read/write the current process RAM directly (the same transport the SDK
 * uses).  Useful for seeding/reading the caller's window. */
uint8_t a2f_maux_peek(uint16_t addr);
void a2f_maux_poke(uint16_t addr, uint8_t value);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_MAUX_H */

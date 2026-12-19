/* maux SDK: the SHA-256 A2CoGS HASH offer + WOZIX_OFFLOAD_TRACE (A2-1832).
 * See sdk/maux/common/cogs_sha.c for the GitHub #14 diagnosis. LLVM-MOS only
 * (it opens the card through cogs_open_default). */
#ifndef _MAUX_COGS_SHA_H
#define _MAUX_COGS_SHA_H

/* Offer one whole input to the card. frame[COGS_HASH_HDR..] holds len bytes;
 * `more` is nonzero when the input continues past them (a file larger than
 * the buffer). 0 = the card's digest is in md and *reason is NULL; -1 = use
 * the 65C02 software SHA-256, with *reason one of
 *   "offload_disabled"  WOZIX_NO_OFFLOAD=1 or WOZIX_OFFLOAD=0 (no card I/O)
 *   "too_large"         over COGS_HASH_MAX (HASH is one-shot) (no card I/O)
 *   "no_card"           no CoGS proven (SYS_KSTAT op 3 / slot scan)
 *   "busy"              another owner holds the FIFO lease
 *   "card_error"        ERROR, deadline or a short $B0 reply
 * `idle` runs between two empty polls (NULL is allowed). */
int cogs_sha256_offer(unsigned char *frame, unsigned len, int more,
                      unsigned char *md, const char **reason,
                      void (*idle)(void));

/* When WOZIX_OFFLOAD_TRACE=1 is set, write to stderr
 *   "<tool>: <name>: backend=cogs" (reason NULL) or
 *   "<tool>: <name>: backend=sw reason=<reason>".
 * Unset (or any other value): one getenv(), no output. */
void cogs_sha_trace(const char *tool, const char *name, const char *reason);

#endif

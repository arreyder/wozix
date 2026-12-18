/* cogs_sha.c -- the SHA-256 card offer and its backend trace (A2-1832).
 *
 * GitHub #14: `sha256sum /bin/msh.real` (46 KiB) took 211.81 s on a real
 * A2CoGS fw 1.51 card with nothing on screen to say the card was never
 * used. Two causes, both by construction rather than a card fault:
 *
 *   1. HASH ($30) is one-shot: data_len must equal the frame's remaining
 *      payload, the host-to-card payload limit is 2,048 bytes, and the card
 *      exposes no SHA-256 midstate or continuation (techref, HASH and
 *      Payload limits). No input over COGS_HASH_MAX (2,045) can ever be
 *      card-hashed, however it is chunked; 46 KiB is software by protocol.
 *   2. The old offer was capped one level lower again, at the owned
 *      service's 1,040-byte staging frame (COGS_HASH_AQ_MAX, 1,037), so
 *      1,038..2,045-byte inputs fell back too.
 *
 * This file lifts (2) -- the caller reads straight into a frame buffer and
 * cogs_aq_hash_frame() sends it without the 1,040-byte copy -- and makes
 * (1) visible: WOZIX_OFFLOAD_TRACE=1 prints which engine hashed each input
 * and why the card did not. The trace costs one getenv() per input and
 * nothing else when unset. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cogs.h>
#include <cogs_port.h>
#include <cogs_sha.h>
#include <offload.h>

int cogs_sha256_offer(unsigned char *frame, unsigned len, int more,
                      unsigned char *md, const char **reason,
                      void (*idle)(void))
{
    static struct cogs_aq aq;
    static struct cogs_port port;
    const char *why;

    if (!maux_offload_enabled())
        why = "offload_disabled";       /* WOZIX_NO_OFFLOAD=1 / OFFLOAD=0 */
    else if (more || len > COGS_HASH_MAX)
        why = "too_large";              /* one-shot HASH, no continuation */
    else if (cogs_open_default(&aq, &port, 0) != 0)
        why = errno == EBUSY ? "busy" : "no_card";
    else if (cogs_aq_hash_frame(&aq, frame, len, md, 10000, idle) != 0)
        why = "card_error";             /* ERROR, timeout or a short $B0 */
    else
        why = NULL;
    if (reason)
        *reason = why;
    return why ? -1 : 0;
}

static void put(const char *s)
{
    (void)write(2, s, strlen(s));
}

void cogs_sha_trace(const char *tool, const char *name, const char *reason)
{
    const char *v = getenv("WOZIX_OFFLOAD_TRACE");

    if (!v || v[0] != '1' || v[1] != '\0')
        return;
    put(tool);
    put(": ");
    put(name);
    if (reason) {
        put(": backend=sw reason=");
        put(reason);
        put("\n");
    } else {
        put(": backend=cogs\n");
    }
}

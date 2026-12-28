/* Shared in-process Slot-1 whole-plane gate (RFC #125 section 3.7).
 *
 * Legacy streaming (wpu_slot1_stream.c) and the dynamic runtime client
 * (wpu_rt.c) both own the same $C090-$C09F window and the same
 * /var/run/wpu-stream.lck lease. The fd-held lease excludes other
 * processes; this tiny shared gate excludes a second context in the same
 * process without pulling the MMIO one-shot paths into size-tight tools. */
#ifndef MAUX_WPU_GATE_H
#define MAUX_WPU_GATE_H

/* Returns 1 when the gate was free and is now held by the caller,
 * 0 when another in-process Slot-1 context already owns the plane. */
int wpu_plane_gate_try(void);
/* Release a gate previously acquired by wpu_plane_gate_try(). */
void wpu_plane_gate_release(void);

#endif

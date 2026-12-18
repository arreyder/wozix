/*
 * a2fpga_synth.h — deterministic synthetic Apple IIe bus-trace scenes.
 *
 * Used by the a2trace CLI (`gen`) and the mutation-fuzz / bridge tests
 * to get realistic a2trace_v1 captures without hardware. Every scene is
 * a pure function of (scene, seed, records): same inputs produce a
 * byte-identical capture, so tests can pin digests.
 *
 * Scenes:
 *   slot-io   6502 loop with $C080-$C0FF slot-I/O bursts, $C000-$C07F
 *             softswitch reads, speaker/keyboard writes.
 *   lc-bank   Language Card bank-switch sequences ($C080-$C08B) with
 *             $D000-$D7FF accesses between switches, plus the video /
 *             display softswitches ($C050-$C057, $C00C/$C00D/$C010).
 *   irq-rti   opcode fetches, an IRQ level window, vector fetch
 *             ($FFFE/$FFFF), handler entry, device ack at $C400 (the
 *             virtual Mockingboard window) and an RTI fetch, then the
 *             main loop again.
 *   dma-wrap  a back-to-back fill burst (delta 1) sized to wrap a small
 *             ring and drive the drop counter.
 *   overrun   sampled cycles plus in-band MARKER overflow/trigger
 *             records (A2F_MARKER_OVERFLOW / A2F_MARKER_TRIGGER).
 *   all       slot-io + lc-bank + irq-rti + an overrun tail (default).
 */
#ifndef A2FPGA_SYNTH_H
#define A2FPGA_SYNTH_H

#include "a2fpga_capture.h"
#include "a2fpga_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    A2F_SCENE_ALL = 0,
    A2F_SCENE_SLOT_IO,
    A2F_SCENE_LC_BANK,
    A2F_SCENE_IRQ_RTI,
    A2F_SCENE_DMA_WRAP,
    A2F_SCENE_OVERRUN,
    A2F_SCENE_EMPTY
} a2f_scene_t;

/* Stable lowercase scene name / parser. parse returns 0 on success,
 * -1 when the name is not a known scene. */
const char *a2f_scene_name(a2f_scene_t scene);
int a2f_scene_parse(const char *name, a2f_scene_t *out);

/* Run a scene through an initialized capture ring. `records` overrides
 * the length of the dma-wrap burst (0 = 4x ring capacity); other scenes
 * ignore it. Returns 0 on success, -1 on NULL cap. */
int a2f_synth_run(a2f_capture_t *cap, a2f_scene_t scene, uint32_t seed,
                  size_t records);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_SYNTH_H */

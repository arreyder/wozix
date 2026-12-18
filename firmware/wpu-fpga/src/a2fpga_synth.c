#include "a2fpga_synth.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Deterministic 32-bit LCG (Numerical Recipes constants). The high    */
/* 24 bits are returned so the low-bit weakness of an LCG does not     */
/* bias address/data selection.                                        */
/* ------------------------------------------------------------------ */

static uint32_t rnd(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

static void push(a2f_capture_t *cap, uint32_t *cyc, uint16_t addr,
                 uint8_t data, uint8_t flags)
{
    (void)a2f_capture_push(cap, *cyc, addr, data, flags);
    *cyc += 1;
}

static void tick(uint32_t *cyc, uint32_t n)
{
    *cyc += n;
}

static uint16_t pick(uint32_t *s, uint16_t base, uint16_t mask)
{
    return (uint16_t)(base + (rnd(s) & mask));
}

/* 6502 loop exercising slot-I/O and softswitch addresses. */
static void scene_slot_io(a2f_capture_t *cap, uint32_t *cyc, uint32_t *s,
                          unsigned iters)
{
    static const uint8_t ops[8] = {0xA9, 0xAD, 0x8D, 0xBD, 0x9D, 0xEA,
                                   0xE8, 0xCA};
    uint16_t pc = 0x0300u;
    unsigned i;

    for (i = 0; i < iters; i++) {
        unsigned k;
        push(cap, cyc, pc, ops[rnd(s) & 7u], A2F_FLAG_SYNC);
        pc = (uint16_t)(0x0300u + ((pc - 0x0300u + (rnd(s) & 3u) + 1u) & 0xFFu));
        tick(cyc, (rnd(s) % 3u) + 2u);
        k = rnd(s) % 8u;
        if (k == 0u) {
            /* Language-card / $C08x switch read. */
            push(cap, cyc, pick(s, 0xC080u, 0x0Fu), (uint8_t)rnd(s),
                 A2F_FLAG_IOSEL);
        } else if (k == 1u || k == 2u) {
            /* Slot-1 style I/O register write. */
            push(cap, cyc, pick(s, 0xC090u, 0x0Fu), (uint8_t)rnd(s),
                 A2F_FLAG_WRITE | A2F_FLAG_IOSEL | A2F_FLAG_DEVSEL);
        } else if (k == 3u) {
            /* Keyboard data (any key down). */
            push(cap, cyc, 0xC000u, 0x80u | (uint8_t)(rnd(s) & 0x7Fu),
                 A2F_FLAG_IOSEL);
        } else if (k == 4u) {
            /* Any-key-down reset / strobe. */
            push(cap, cyc, 0xC010u, 0x00u, A2F_FLAG_IOSEL);
        } else if (k == 5u) {
            /* Speaker toggle. */
            push(cap, cyc, 0xC030u, 0x00u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL);
        } else if (k == 6u) {
            /* Video / display softswitches. */
            push(cap, cyc, pick(s, 0xC050u, 0x07u), 0x00u, A2F_FLAG_IOSEL);
        } else {
            /* Plain RAM write. */
            push(cap, cyc, pick(s, 0x2000u, 0xFFu), (uint8_t)rnd(s),
                 A2F_FLAG_WRITE);
        }
        tick(cyc, (rnd(s) % 4u) + 1u);
    }
}

/* Language Card bank-switch sequences with $D000-$D7FF accesses. */
static void scene_lc_bank(a2f_capture_t *cap, uint32_t *cyc, uint32_t *s)
{
    static const uint16_t lc[8] = {0xC080u, 0xC081u, 0xC082u, 0xC083u,
                                   0xC088u, 0xC089u, 0xC08Au, 0xC08Bu};
    static const uint16_t video[12] = {0xC050u, 0xC051u, 0xC052u, 0xC053u,
                                       0xC054u, 0xC055u, 0xC056u, 0xC057u,
                                       0xC00Cu, 0xC00Du, 0xC011u, 0xC010u};
    unsigned i;

    for (i = 0u; i < 8u; i++) {
        push(cap, cyc, (uint16_t)(0x0300u + i), 0xADu, A2F_FLAG_SYNC);
        tick(cyc, 2u);
        push(cap, cyc, lc[i], 0x00u, A2F_FLAG_IOSEL);
        tick(cyc, 2u);
        push(cap, cyc, pick(s, 0xD000u, 0x07FFu), (uint8_t)rnd(s), 0x00u);
        tick(cyc, 3u);
        push(cap, cyc, pick(s, 0xD000u, 0x07FFu), (uint8_t)rnd(s), 0x00u);
        tick(cyc, 2u);
    }
    for (i = 0u; i < 12u; i++) {
        push(cap, cyc, (uint16_t)(0x0310u + i), 0x8Du, A2F_FLAG_SYNC);
        tick(cyc, 2u);
        push(cap, cyc, video[i], (uint8_t)rnd(s),
             ((i & 1u) != 0u) ? (A2F_FLAG_WRITE | A2F_FLAG_IOSEL)
                              : A2F_FLAG_IOSEL);
        tick(cyc, 2u + (rnd(s) % 3u));
        push(cap, cyc, pick(s, 0x2000u, 0x7Fu), (uint8_t)rnd(s),
             A2F_FLAG_WRITE);
        tick(cyc, 2u);
    }
}

/* Opcode fetches, an IRQ level window, vector fetch, handler entry,
 * device ack ($C400 virtual Mockingboard window) and an RTI fetch. */
static void scene_irq_rti(a2f_capture_t *cap, uint32_t *cyc, uint32_t *s)
{
    unsigned i;

    for (i = 0u; i < 6u; i++) {
        push(cap, cyc, (uint16_t)(0x0300u + i), 0xEAu, A2F_FLAG_SYNC);
        tick(cyc, 2u);
    }
    /* IRQ asserted: CLI-style fetch, stack pushes, vector reads. */
    push(cap, cyc, 0x0306u, 0x58u, A2F_FLAG_SYNC | A2F_FLAG_IRQ);
    tick(cyc, 2u);
    push(cap, cyc, 0x01F0u, 0x03u, A2F_FLAG_WRITE | A2F_FLAG_IRQ);
    tick(cyc, 1u);
    push(cap, cyc, 0x01EFu, 0x06u, A2F_FLAG_WRITE | A2F_FLAG_IRQ);
    tick(cyc, 1u);
    push(cap, cyc, 0x01EEu, 0x20u, A2F_FLAG_WRITE | A2F_FLAG_IRQ);
    tick(cyc, 1u);
    push(cap, cyc, 0xFFFEu, 0x00u, A2F_FLAG_IRQ);
    tick(cyc, 1u);
    push(cap, cyc, 0xFFFFu, 0x04u, A2F_FLAG_IRQ);
    tick(cyc, 1u);
    /* Handler. */
    push(cap, cyc, 0x0400u, 0x48u, A2F_FLAG_SYNC | A2F_FLAG_IRQ);
    tick(cyc, 2u);
    push(cap, cyc, 0xC400u, 0x5Au,
         A2F_FLAG_IOSEL | A2F_FLAG_DEVSEL | A2F_FLAG_IRQ);
    tick(cyc, 3u);
    push(cap, cyc, 0x0401u, 0x8Du, A2F_FLAG_SYNC);
    tick(cyc, 2u);
    push(cap, cyc, 0x2020u, 0x5Au, A2F_FLAG_WRITE);
    tick(cyc, 2u);
    push(cap, cyc, 0x0404u, 0x68u, A2F_FLAG_SYNC);
    tick(cyc, 2u);
    push(cap, cyc, 0x0405u, 0x40u, A2F_FLAG_SYNC); /* RTI fetch */
    tick(cyc, 2u);
    /* Back to the main loop. */
    for (i = 0u; i < 4u; i++) {
        push(cap, cyc, (uint16_t)(0x0310u + i), 0xEAu, A2F_FLAG_SYNC);
        tick(cyc, 2u + (rnd(s) & 1u));
    }
}

/* Back-to-back fill burst; sized to wrap small rings. */
static void scene_dma_wrap(a2f_capture_t *cap, uint32_t *cyc, uint32_t *s,
                           unsigned records)
{
    unsigned n = records;
    unsigned i;

    if (n == 0u) {
        n = (unsigned)(cap->capacity * 4u);
    }
    for (i = 0u; i < n; i++) {
        push(cap, cyc, (uint16_t)(0x0400u + (i & 0x3FFu)),
             (uint8_t)((i * 7u) + rnd(s)), A2F_FLAG_WRITE);
        tick(cyc, 1u);
    }
}

/* Sampled cycles plus in-band overflow/trigger markers. */
static void scene_overrun(a2f_capture_t *cap, uint32_t *cyc, uint32_t *s)
{
    unsigned i;

    for (i = 0u; i < 8u; i++) {
        push(cap, cyc, (uint16_t)(0x0300u + i), 0xEAu, A2F_FLAG_SYNC);
        tick(cyc, 2u);
    }
    push(cap, cyc, 0x0000u, A2F_MARKER_OVERFLOW, A2F_FLAG_MARKER);
    tick(cyc, 1u);
    for (i = 0u; i < 6u; i++) {
        push(cap, cyc, (uint16_t)(0x0400u + i), 0x60u, A2F_FLAG_SYNC);
        tick(cyc, 2u + (rnd(s) & 1u));
    }
    push(cap, cyc, 0x0000u, A2F_MARKER_TRIGGER, A2F_FLAG_MARKER);
    tick(cyc, 1u);
    for (i = 0u; i < 4u; i++) {
        push(cap, cyc, (uint16_t)(0x0500u + i), 0xA9u, A2F_FLAG_SYNC);
        tick(cyc, 2u);
    }
    push(cap, cyc, 0x0000u, A2F_MARKER_OVERFLOW, A2F_FLAG_MARKER);
    tick(cyc, 1u);
}

const char *a2f_scene_name(a2f_scene_t scene)
{
    switch (scene) {
    case A2F_SCENE_ALL:      return "all";
    case A2F_SCENE_SLOT_IO:  return "slot-io";
    case A2F_SCENE_LC_BANK:  return "lc-bank";
    case A2F_SCENE_IRQ_RTI:  return "irq-rti";
    case A2F_SCENE_DMA_WRAP: return "dma-wrap";
    case A2F_SCENE_OVERRUN:  return "overrun";
    case A2F_SCENE_EMPTY:    return "empty";
    default:                 return "unknown";
    }
}

int a2f_scene_parse(const char *name, a2f_scene_t *out)
{
    static const a2f_scene_t scenes[] = {
        A2F_SCENE_ALL,     A2F_SCENE_SLOT_IO, A2F_SCENE_LC_BANK,
        A2F_SCENE_IRQ_RTI, A2F_SCENE_DMA_WRAP, A2F_SCENE_OVERRUN,
        A2F_SCENE_EMPTY
    };
    size_t i;

    if (name == NULL || out == NULL) {
        return -1;
    }
    for (i = 0u; i < sizeof(scenes) / sizeof(scenes[0]); i++) {
        if (strcmp(name, a2f_scene_name(scenes[i])) == 0) {
            *out = scenes[i];
            return 0;
        }
    }
    return -1;
}

int a2f_synth_run(a2f_capture_t *cap, a2f_scene_t scene, uint32_t seed,
                  size_t records)
{
    uint32_t s = seed;
    uint32_t cyc = 0u;

    if (cap == NULL) {
        return -1;
    }
    switch (scene) {
    case A2F_SCENE_SLOT_IO:
        scene_slot_io(cap, &cyc, &s, 64u);
        break;
    case A2F_SCENE_LC_BANK:
        scene_lc_bank(cap, &cyc, &s);
        break;
    case A2F_SCENE_IRQ_RTI:
        scene_irq_rti(cap, &cyc, &s);
        break;
    case A2F_SCENE_DMA_WRAP:
        scene_dma_wrap(cap, &cyc, &s, (unsigned)records);
        break;
    case A2F_SCENE_OVERRUN:
        scene_overrun(cap, &cyc, &s);
        break;
    case A2F_SCENE_EMPTY:
        /* valid 48-byte header, zero records */
        break;
    case A2F_SCENE_ALL:
    default:
        scene_slot_io(cap, &cyc, &s, 24u);
        scene_lc_bank(cap, &cyc, &s);
        scene_irq_rti(cap, &cyc, &s);
        scene_overrun(cap, &cyc, &s);
        break;
    }
    return 0;
}

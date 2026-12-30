/*
 * vr6502_fixture.h — deterministic vrEmu6502 fixture bootstrap (A2-1596).
 *
 * vrEmu6502New()/vrEmu6502Reset() never initialize `flags` or `sp` (Reset
 * only clears D and sets I/U/B on 65C02; C/Z/V/N and SP are left as malloc
 * garbage), so a program that does not set them sees nondeterministic
 * pushed P/stack contents and captures are not reproducible. This broke
 * the A2-1593 cross-run `a2trace diff` determinism gate, where the IRQ
 * frame's pushed P value flipped carry/V between runs.
 *
 * Every WPU 65C02 fixture must run this prologue (which sets I/C/V and
 * SP=$FD, with LDX setting known Z/N, while 65C02 Reset supplies I=1/D=0)
 * before its own body:
 *
 *   uint16_t start = vr6502_fixture_load(mem, 0x0300, body, sizeof body);
 *   cpu = vrEmu6502New(CPU_W65C02, read, write);
 *   vrEmu6502SetPC(cpu, start);  -- the prologue executes, then falls
 *                                  through into the body
 *
 * The body is linked for `addr + 6`, so body-internal absolute targets
 * must account for the six prologue bytes (position-independent branches
 * keep their offsets).
 */
#ifndef VR6502_FIXTURE_H
#define VR6502_FIXTURE_H

#include <stddef.h>
#include <stdint.h>

#include "vrEmu6502.h"

#define VR6502_FIXTURE_PROLOGUE_LEN 6u

static const uint8_t vr6502_fixture_prologue[VR6502_FIXTURE_PROLOGUE_LEN] = {
    0x78,       /* SEI          */
    0xB8,       /* CLV          */
    0x18,       /* CLC          */
    0xA2, 0xFD, /* LDX #$FD     */
    0x9A        /* TXS          */
};

/* Copy the prologue then `body` into `mem` at `addr`; returns the PC to
 * start at (the prologue address) for vrEmu6502SetPC(). */
static uint16_t vr6502_fixture_load(uint8_t *mem, uint16_t addr,
                                    const uint8_t *body, size_t body_len)
{
    size_t i;
    for (i = 0u; i < VR6502_FIXTURE_PROLOGUE_LEN; i++) {
        mem[(size_t)addr + i] = vr6502_fixture_prologue[i];
    }
    for (i = 0u; i < body_len; i++) {
        mem[(size_t)addr + VR6502_FIXTURE_PROLOGUE_LEN + i] = body[i];
    }
    return addr;
}

#endif /* VR6502_FIXTURE_H */

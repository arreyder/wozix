/* chime_core.h -- the P4.2 Wozix Buddy Holly boot chime (A2-1074).
 *
 * The sequence lives here and is included by three translation units, so
 * it exists and is verified exactly once:
 *   apps/maux/chime.c            the tool (/bin/chime)
 *   apps/maux/chime_bare.c       the a2emu65 rig (scripts/test-boot-chime.py)
 *   apps/maux/chime_core_test.c  the host leg of the same test
 *
 * The card is the standard Mockingboard an A2FPGA answers as: a 6522 VIA
 * in slot 4 at $C400 whose port A is the AY-3-8910's data bus and whose
 * port B drives the AY control bus -- bit 0 = BC1, bit 1 = BDIR, bit 2 =
 * /RESET (the AY runs while bit 2 is 1).  That is MAME's a2bus_ayboard
 * (`via1_out_a`/`via1_out_b`) and the A2FPGA's hdl/mockingboard/
 * mockingboard.sv (`.BDIR(pb_l_o[1]), .BC(pb_l_o[0]), .RESET(~pb_l_o[2])`)
 * exactly.  An AY register write is the AY bus's latch cycle (BDIR=1,
 * BC1=1: the register number), then its write cycle (BDIR=1, BC1=0: the
 * data).  The AY latches on the FALLING edge of each cycle, so ORB must
 * return to idle -- and port A must hold -- between the two: the exact
 * order is IDLE -> ORA(reg) -> LATCH -> IDLE -> ORA(val) -> WRITE ->
 * IDLE (A2-1161: with ORA changed inside the latch window, the real
 * Slot 4 A2FPGA AY latched the data byte as the register address and
 * emitted static).
 *
 * The music is docs/BRANDING.md's "Boot Chime Sequence Spec" (121 BPM,
 * eighth note = 15 ticks at 60 Hz): the period table, the +2 semitone
 * bend around C6 and the volume decay of the held final note are in
 * chime_play() below, one line per spec row.
 */
#ifndef CHIME_CORE_H
#define CHIME_CORE_H

#include <stdint.h>

/* 6522 VIA register offsets from the slot-4 base ($C400) */
#define CHIME_ORB      0x00
#define CHIME_ORA      0x01
#define CHIME_DDRB     0x02
#define CHIME_DDRA     0x03
#define CHIME_T1LL     0x06

/* VIA port B: the AY control bus.  Bit 0 = BC1, bit 1 = BDIR, bit 2 =
 * /RESET (high = the AY runs); the top bits are unconnected. */
#define CHIME_CTRL_IDLE   0x04  /* no bus cycle, out of reset */
#define CHIME_CTRL_LATCH  0x07  /* BDIR=1, BC1=1: register number */
#define CHIME_CTRL_WRITE  0x06  /* BDIR=1, BC1=0: data */

/* AY-3-8910 registers (channel A tone, mixer, the three volumes) */
#define CHIME_AY_A_LO    0x00
#define CHIME_AY_A_HI    0x01
#define CHIME_AY_MIXER   0x07
#define CHIME_AY_A_VOL   0x08
#define CHIME_AY_B_VOL   0x09
#define CHIME_AY_C_VOL   0x0A

#define CHIME_VOLUME     12     /* the chiptune level: loud, not full scale */

#ifdef CHIME_HOST
/* the host rig owns the card: it can be present or floating, and every
 * access is logged for scripts/test-boot-chime.py */
uint8_t chime_io_read(uint8_t reg);
void    chime_io_write(uint8_t reg, uint8_t val);
#else
static inline uint8_t chime_io_read(uint8_t reg)
{
    return *(volatile uint8_t *)(0xC400u + reg);
}

static inline void chime_io_write(uint8_t reg, uint8_t val)
{
    *(volatile uint8_t *)(0xC400u + reg) = val;
}
#endif

/* one 60 Hz tick: the tool sleeps it, the host rig records it and the
 * a2emu65 rig marks it (both tests count ticks, so it must not be open
 * coded in here) */
void chime_delay_ticks(uint16_t ticks);

/* ---- the 6522 -> AY register write ----
 *
 * One operation is exactly IDLE -> ORA(reg) -> LATCH -> IDLE -> ORA(val)
 * -> WRITE -> IDLE: the IDLE between LATCH and ORA(val) is the address
 * latch edge (the AY samples the register number when BDIR:BC1 leaves
 * 11), and the WRITE-to-IDLE is the data latch edge.  Port A must not
 * change inside either window (A2-1161). */
static void chime_ay_write(uint8_t reg, uint8_t val)
{
    chime_io_write(CHIME_ORB, CHIME_CTRL_IDLE);
    chime_io_write(CHIME_ORA, reg);
    chime_io_write(CHIME_ORB, CHIME_CTRL_LATCH);
    chime_io_write(CHIME_ORB, CHIME_CTRL_IDLE);
    chime_io_write(CHIME_ORA, val);
    chime_io_write(CHIME_ORB, CHIME_CTRL_WRITE);
    chime_io_write(CHIME_ORB, CHIME_CTRL_IDLE);
}

static void chime_ay_set_period(uint16_t period)
{
    chime_ay_write(CHIME_AY_A_LO, (uint8_t)(period & 0xFF));
    chime_ay_write(CHIME_AY_A_HI, (uint8_t)(period >> 8));
}

static void chime_ay_set_volume(uint8_t vol)
{
    chime_ay_write(CHIME_AY_A_VOL, vol);
}

/* ---- presence ----
 *
 * The kernel's own Mockingboard probe (TIMER_PRB_MB in
 * third_party/src/maux-patched/src/kernel/timer.s, the method viaprobe
 * documents as proven): T1L-L reads back what is written to it, touches
 * neither a port pin nor any timer state, and two distinct values in a
 * row cannot come off a floating bus.  The byte the kernel armed T1 with
 * is written back before returning, so a running 60 Hz tick is not
 * disturbed.
 */
static uint8_t chime_probe(void)
{
    uint8_t saved = chime_io_read(CHIME_T1LL);
    uint8_t found = 1;

    chime_io_write(CHIME_T1LL, 0xA5);
    if (chime_io_read(CHIME_T1LL) != 0xA5)
        found = 0;
    if (found) {
        chime_io_write(CHIME_T1LL, 0x5A);
        if (chime_io_read(CHIME_T1LL) != 0x5A)
            found = 0;
    }
    chime_io_write(CHIME_T1LL, saved);
    return found;
}

/* ---- the boot command line ---- */

/* Is the boot option line a "nochime" word?  /boot/cmdline is the same
 * line a2boot parses (nodrv=, timer=, ...); the word is what the owner
 * writes to boot silently. */
static uint8_t chime_nochime(const char *line)
{
    static const char word[] = "nochime";
    uint8_t i;

    while (*line) {
        if ((uint8_t)*line <= ' ') {
            line++;
            continue;
        }
        for (i = 0; word[i] && line[i] == word[i]; i++)
            ;
        if (word[i] == '\0' && (uint8_t)line[i] <= ' ')
            return 1;
        while ((uint8_t)*line > ' ')
            line++;
    }
    return 0;
}

/* ---- the sequence ----
 *
 * docs/BRANDING.md rows 1-9, in ticks at 60 Hz.  Notes 4-6 are the bend:
 * note 4 holds Bb5 and bends up to C6 over its last five ticks, note 5
 * holds the peak, note 6 releases from C6 back to Bb5 over its first
 * five.  The half note lets its volume fall from 12 to 1 over twelve
 * five-tick steps; the teardown writes the silent 0.
 */

static void chime_note(uint16_t period, uint8_t ticks)
{
    chime_ay_set_period(period);
    chime_delay_ticks(ticks);
}

/* hold `period` for `hold` ticks, then step through the bend, one value
 * per tick */
static void chime_bend(uint16_t period, uint8_t hold,
                       const uint8_t *ramp, uint8_t steps)
{
    uint8_t i;

    chime_ay_set_period(period);
    if (hold)
        chime_delay_ticks(hold);
    for (i = 0; i < steps; i++) {
        chime_ay_set_period(ramp[i]);
        chime_delay_ticks(1);
    }
}

static void chime_decay(uint16_t period, uint8_t ticks)
{
    uint8_t vol = CHIME_VOLUME;

    chime_ay_set_period(period);
    while (ticks) {
        uint8_t n = ticks > 5 ? 5 : ticks;

        chime_ay_set_volume(vol);
        chime_delay_ticks(n);
        ticks = (uint8_t)(ticks - n);
        if (vol)
            vol--;
    }
}

static void chime_play(void)
{
    /* Bb5 -> C6, +2 semitones (2^(2/12) = 1.122; 69/61 = 1.131) */
    static const uint8_t bend_up[5]   = { 69, 67, 65, 63, 61 };
    static const uint8_t bend_down[5] = { 61, 63, 65, 67, 69 };

    chime_io_write(CHIME_DDRA, 0xFF);
    chime_io_write(CHIME_DDRB, 0xFF);
    chime_io_write(CHIME_ORB, 0x00);            /* the AY in reset */
    chime_io_write(CHIME_ORB, CHIME_CTRL_IDLE); /* out of reset, idle */
    chime_ay_write(CHIME_AY_MIXER, 0x3E);       /* tone A only */
    chime_ay_write(CHIME_AY_B_VOL, 0x00);       /* B and C stay silent */
    chime_ay_write(CHIME_AY_C_VOL, 0x00);
    chime_ay_set_volume(CHIME_VOLUME);

    chime_note(77, 15);                         /* 1 Ab5 */
    chime_note(97, 15);                         /* 2 E5 */
    chime_note(77, 15);                         /* 3 Ab5 */
    chime_bend(69, 10, bend_up, 5);             /* 4 Bb5, bend up at the end */
    chime_note(61, 15);                         /* 5 C6, the peak */
    chime_bend(61, 0, bend_down, 5);            /* 6 Bb5, release the bend */
    chime_note(69, 10);
    chime_note(77, 15);                         /* 7 Ab5 */
    chime_note(92, 15);                         /* 8 F5 */
    chime_decay(103, 60);                       /* 9 Eb5, let ring */

    chime_ay_write(CHIME_AY_A_VOL, 0x00);       /* clean silence ... */
    chime_ay_write(CHIME_AY_MIXER, 0x3F);       /* ... all channels off ... */
    chime_io_write(CHIME_ORB, 0x00);            /* ... and back in reset */
}

/* Probe, then play unless the boot line says no.  Returns 1 if the chime
 * played.  No command line (a NULL or empty string) plays. */
static uint8_t chime_boot(const char *cmdline)
{
    if (cmdline && chime_nochime(cmdline))
        return 0;
    if (!chime_probe())
        return 0;
    chime_play();
    return 1;
}

#endif /* CHIME_CORE_H */

/* lsslot_core.h -- pure C slot-ROM signature decoding (A2-648, A2-1477).
 *
 * Faithful to apps/ramworks/hwprobe.s's documented scan (the same values the
 * commissioning runbook describes), which reads only side-effect-free offsets
 * first and touches $Cn01/$Cn03 only for the Disk II/SmartPort pattern.
 * Host-testable: the decision table is a pure function of the four bytes.
 *
 * A2-1477: the class table and the card names live in slot_sig.h, shared with
 * the top -c Slots: row; this header keeps the bus probes whose access is
 * injected (W5100, 6522 VIA) and the A2Pico2 page recognizer (which needs the
 * CRC below).  The LSS_* names are aliases so existing callers and tests keep
 * working. */
#ifndef LSSLOT_CORE_H
#define LSSLOT_CORE_H

#include <stdint.h>

#include "slot_sig.h"

#define LSS_NONE      SLOT_SIG_NONE
#define LSS_SMARTPORT SLOT_SIG_SMARTPORT
#define LSS_DISKII    SLOT_SIG_DISKII
#define LSS_PRODOSBLK SLOT_SIG_PRODOSBLK
#define LSS_SSC       SLOT_SIG_SSC
#define LSS_MOUSE     SLOT_SIG_MOUSE
#define LSS_PRINTER   SLOT_SIG_PRINTER
#define LSS_PASCAL    SLOT_SIG_PASCAL
#define LSS_A2PICO    SLOT_SIG_A2PICO
#define LSS_COGS      SLOT_SIG_COGS
#define LSS_W5100     SLOT_SIG_W5100
#define LSS_MB        SLOT_SIG_MB
#define LSS_NSC       SLOT_SIG_NSC
#define LSS_RAMFACTOR SLOT_SIG_RAMFACTOR

static inline const char *lss_name(unsigned type)
{
    return slot_sig_name(type);
}

/* Classify one slot from its ROM bytes. b01/b03 are used only after the
 * side-effect-free pattern matched (see hwprobe.s's ordering note).  A2-1477:
 * the table (Tech Note #8 firmware IDs, ProDOS block family) is
 * slot_sig_classify, shared with top -c. */
static inline unsigned lss_classify(uint8_t b01, uint8_t b03, uint8_t b05, uint8_t b07, uint8_t b0b, uint8_t b0c)
{
    return slot_sig_classify(b01, b03, b05, b07, b0b, b0c);
}

/* ---- A2-934: the A2Pico softSP and the Uthernet II -------------------------
 *
 * softSP is a SmartPort card ($Cn01/03/05/07 = $20 $00 $03 $00 like any other) whose
 * ROM page carries "6ASoftSP" in its tail; its block entry is $Cn00 + [$CnFF] ($0A on
 * the bench card, so $C50A, and the SmartPort dispatch three bytes on, $C50D). Only
 * pure reads of the card's own ROM page, and only once the SmartPort signature matched:
 * lsslot -v reads that page for its CRC anyway. */
static inline int lss_softsp(const volatile unsigned char *page)
{
    return slot_sig_softsp(page);
}

/* The Uthernet II is a WIZnet W5100 behind four registers in the slot's device-select page,
 * $C080 + 16 * slot + 4 to + 7: the mode register MR (bit 0 IND, bit 1 AI, bit 7 RST), the
 * indirect address pair IDM_AR0/IDM_AR1 and the data port IDM_DR. The card has no ROM, so
 * the ROM scan shows nothing there (and in slot 3 the //e's internal 80-column ROM answers
 * at $C3xx whatever is plugged in): the registers are all there is to look at.
 *
 * lss_w5100 reads the three it will change, sets MR to IND|AI, reads the retry time RTR
 * ($0017-$0018) and the retry count RCR ($0019) through the address pair, and puts MR and
 * the address back (MR without bit 7, the chip's reset: it never reads as set on a W5100, and
 * is never written): six writes to + 4 to + 6 and nothing else, no access outside the four
 * registers. A reset chip has RTR = $07D0 and RCR = $08; anything else (including a W5100
 * whose driver changed them) is "not seen", and so is a bus that floats or a card that
 * merely remembers what is written to it. The caller does not call this for a slot whose
 * ROM it recognised: a Disk II's phases, an SSC's registers and the rest are not ours to
 * write. The access macros are the test's hook. */
#ifndef LSS_IO_RD
#define LSS_IO_RD(io, r)    ((io)[(r)])
#define LSS_IO_WR(io, r, v) ((io)[(r)] = (unsigned char)(v))
#endif
#define LSS_W5100_MR   4
#define LSS_W5100_AR0  5
#define LSS_W5100_AR1  6
#define LSS_W5100_DR   7
#define LSS_W5100_RTR  0x07D0u
#define LSS_W5100_RCR  0x08u

static inline int lss_w5100(volatile unsigned char *io, unsigned *rtr, unsigned *rcr)
{
    unsigned char mr = LSS_IO_RD(io, LSS_W5100_MR);
    unsigned char a0 = LSS_IO_RD(io, LSS_W5100_AR0);
    unsigned char a1 = LSS_IO_RD(io, LSS_W5100_AR1);
    unsigned char hi, lo, rc;

    LSS_IO_WR(io, LSS_W5100_MR, 0x03);          /* indirect bus, address auto-increment */
    LSS_IO_WR(io, LSS_W5100_AR0, 0x00);
    LSS_IO_WR(io, LSS_W5100_AR1, 0x17);         /* RTR */
    hi = LSS_IO_RD(io, LSS_W5100_DR);
    lo = LSS_IO_RD(io, LSS_W5100_DR);
    rc = LSS_IO_RD(io, LSS_W5100_DR);           /* RCR, $0019 */
    LSS_IO_WR(io, LSS_W5100_AR0, a0);
    LSS_IO_WR(io, LSS_W5100_AR1, a1);
    LSS_IO_WR(io, LSS_W5100_MR, mr & 0x7F);     /* RST (bit 7) reads 0 on a W5100: never send it */
    *rtr = (unsigned)((hi << 8) | lo);
    *rcr = rc;
    return *rtr == LSS_W5100_RTR && *rcr == LSS_W5100_RCR;
}

/* ---- A2-1250: the Mockingboard's 6522 VIA ----------------------------------
 *
 * The physical //e's Slot 4 A2FPGA Multicard (HD Video + Mockingboard) showed
 * "none": the card carries no ROM, so the $Cn05/$Cn07 signature scan has
 * nothing to read, and it is not a W5100 either.
 *
 * The VIA is found the way the kernel's own TIMER_PRB_MB does it -- the method
 * viaprobe.c documents as proven: T1L-L ($Cn06) is a LATCH, it reads back what
 * is written to it, while an empty slot returns the //e video scanner on the
 * floating bus and cannot echo two distinct values in a row. The saved byte is
 * written back before returning, so a running T1 is not disturbed.
 *
 * The base is the card's own $Cn00 page -- the same one TIMER_PRB_MB ($C406),
 * viaprobe.c's via_base() and chime.c use -- because that is where the bench's
 * Slot 4 A2FPGA Multicard answers; the sim's --mockingboard models it there
 * too (os/maux/a2boot/test/sim.c).
 *
 * What this probe deliberately does NOT touch, and why (the kernel's 60 Hz
 * scheduler owns Slot 4 VIA #1's T1 in free-run mode):
 *   - T1C-L ($Cn04) is never READ: that read is TIMER_ISR_MB's IRQ ack, so a
 *     tool doing it would steal a tick (viaprobe.c's rule). This is also why
 *     a "T1C-L ticking" probe is not used here.
 *   - T1C-H ($Cn05) is never written: that write transfers the latches into the
 *     counter and restarts it.
 *   - ACR ($Cn0B), IER writes ($Cn0E), PCR ($Cn0C) and the ports are never
 *     written, so no timer mode and no sound state is mutated. The IER READ is
 *     the second half of the signature: a 6522 returns the enabled bits with
 *     bit 7 set at all times (viaprobe.c's via_kernel_owned relies on it),
 *     which a bus with nothing driving it does not hold after the echo above.
 *
 * The probe runs only for a slot the ROM scan and the W5100 probe both called
 * NONE, and never for slot 3 with the internal 80-column ROM mapped (the VIA's
 * page is the ROM there, so there is nothing to echo and nothing to poke).
 * An SSC, a Disk II/SmartPort ROM and a softSP are never written to either.
 * lss_wants_via below is that rule, and the host test checks it.
 */
#define LSS_VIA_T1LL   0x06
#define LSS_VIA_IER    0x0E
#define LSS_VIA_ECHO1  0xA5
#define LSS_VIA_ECHO2  0x5A

static inline int lss_via(volatile unsigned char *p)
{
    unsigned char latch = LSS_IO_RD(p, LSS_VIA_T1LL);
    int ok = 0;

    LSS_IO_WR(p, LSS_VIA_T1LL, LSS_VIA_ECHO1);
    if (LSS_IO_RD(p, LSS_VIA_T1LL) == LSS_VIA_ECHO1) {
        LSS_IO_WR(p, LSS_VIA_T1LL, LSS_VIA_ECHO2);
        if (LSS_IO_RD(p, LSS_VIA_T1LL) == LSS_VIA_ECHO2)
            ok = (LSS_IO_RD(p, LSS_VIA_IER) & 0x80) != 0;
    }
    LSS_IO_WR(p, LSS_VIA_T1LL, latch);      /* put the latch back: T1 untouched */
    return ok;
}

/* A2-1250: the slots the VIA probe is for. A slot whose ROM matched (SSC, Disk
 * II, SmartPort, any card with a signature) is never written to, neither is one
 * the W5100 probe already claimed, and neither is the slot 3 whose $C3xx is the
 * //e's internal 80-column ROM. Pure, so the host test can hold the rule. */
static inline int lss_wants_via(unsigned type, int w5100, int internal)
{
    return type == LSS_NONE && !w5100 && !internal;
}

/* $FBB3/$FBC0 = the //e ROM bytes: $06 and $E0 are the enhanced pair. */
static inline const char *lss_rom(uint8_t fbb3, uint8_t fbc0)
{
    if (fbb3 == 0x06 && fbc0 == 0xE0) return "IIe enhanced";
    if (fbb3 == 0x06) return "IIe (unenhanced)";
    if (fbb3 == 0xEA && fbc0 == 0x00) return "IIe (enhanced, EA/00 pair)";
    return "unknown";
}

/* ---- A2-894: lsslot -v helpers -----------------------------------------
 * CRC-16/CCITT-FALSE (poly $1021, init $FFFF, no reflection, no final xor)
 * over a bus page. The pointer is volatile and the loop only reads, so it is
 * safe over ROM and slot-ROM space; the host test uses the same function on a
 * plain buffer ("123456789" must give $29B1, the standard check value). */
static inline unsigned lss_crc_update(unsigned crc, const volatile unsigned char *p, int n)
{
    int i;
    /* Byte fold (A2-1050): the eight CCITT steps collapsed into one
     * update, same algebra as slip_crc16/net.c crc16().
     * A2-1800: byte table replaces the fold's shifts/xors per byte
     * (same CRC-16/CCITT-FALSE; check value "123456789" -> $29B1). */
    static const unsigned short lss_crc_tab[256] = {
        0x0000,0x1021,0x2042,0x3063,0x4084,0x50A5,0x60C6,0x70E7,
        0x8108,0x9129,0xA14A,0xB16B,0xC18C,0xD1AD,0xE1CE,0xF1EF,
        0x1231,0x0210,0x3273,0x2252,0x52B5,0x4294,0x72F7,0x62D6,
        0x9339,0x8318,0xB37B,0xA35A,0xD3BD,0xC39C,0xF3FF,0xE3DE,
        0x2462,0x3443,0x0420,0x1401,0x64E6,0x74C7,0x44A4,0x5485,
        0xA56A,0xB54B,0x8528,0x9509,0xE5EE,0xF5CF,0xC5AC,0xD58D,
        0x3653,0x2672,0x1611,0x0630,0x76D7,0x66F6,0x5695,0x46B4,
        0xB75B,0xA77A,0x9719,0x8738,0xF7DF,0xE7FE,0xD79D,0xC7BC,
        0x48C4,0x58E5,0x6886,0x78A7,0x0840,0x1861,0x2802,0x3823,
        0xC9CC,0xD9ED,0xE98E,0xF9AF,0x8948,0x9969,0xA90A,0xB92B,
        0x5AF5,0x4AD4,0x7AB7,0x6A96,0x1A71,0x0A50,0x3A33,0x2A12,
        0xDBFD,0xCBDC,0xFBBF,0xEB9E,0x9B79,0x8B58,0xBB3B,0xAB1A,
        0x6CA6,0x7C87,0x4CE4,0x5CC5,0x2C22,0x3C03,0x0C60,0x1C41,
        0xEDAE,0xFD8F,0xCDEC,0xDDCD,0xAD2A,0xBD0B,0x8D68,0x9D49,
        0x7E97,0x6EB6,0x5ED5,0x4EF4,0x3E13,0x2E32,0x1E51,0x0E70,
        0xFF9F,0xEFBE,0xDFDD,0xCFFC,0xBF1B,0xAF3A,0x9F59,0x8F78,
        0x9188,0x81A9,0xB1CA,0xA1EB,0xD10C,0xC12D,0xF14E,0xE16F,
        0x1080,0x00A1,0x30C2,0x20E3,0x5004,0x4025,0x7046,0x6067,
        0x83B9,0x9398,0xA3FB,0xB3DA,0xC33D,0xD31C,0xE37F,0xF35E,
        0x02B1,0x1290,0x22F3,0x32D2,0x4235,0x5214,0x6277,0x7256,
        0xB5EA,0xA5CB,0x95A8,0x8589,0xF56E,0xE54F,0xD52C,0xC50D,
        0x34E2,0x24C3,0x14A0,0x0481,0x7466,0x6447,0x5424,0x4405,
        0xA7DB,0xB7FA,0x8799,0x97B8,0xE75F,0xF77E,0xC71D,0xD73C,
        0x26D3,0x36F2,0x0691,0x16B0,0x6657,0x7676,0x4615,0x5634,
        0xD94C,0xC96D,0xF90E,0xE92F,0x99C8,0x89E9,0xB98A,0xA9AB,
        0x5844,0x4865,0x7806,0x6827,0x18C0,0x08E1,0x3882,0x28A3,
        0xCB7D,0xDB5C,0xEB3F,0xFB1E,0x8BF9,0x9BD8,0xABBB,0xBB9A,
        0x4A75,0x5A54,0x6A37,0x7A16,0x0AF1,0x1AD0,0x2AB3,0x3A92,
        0xFD2E,0xED0F,0xDD6C,0xCD4D,0xBDAA,0xAD8B,0x9DE8,0x8DC9,
        0x7C26,0x6C07,0x5C64,0x4C45,0x3CA2,0x2C83,0x1CE0,0x0CC1,
        0xEF1F,0xFF3E,0xCF5D,0xDF7C,0xAF9B,0xBFBA,0x8FD9,0x9FF8,
        0x6E17,0x7E36,0x4E55,0x5E74,0x2E93,0x3EB2,0x0ED1,0x1EF0
    };
    for (i = 0; i < n; i++) {
        crc = ((crc << 8) ^ lss_crc_tab[((crc >> 8) ^ p[i]) & 0xFFu]) & 0xFFFFu;
    }
    return crc;
}

static inline unsigned lss_crc16(const volatile unsigned char *p, int n)
{
    return lss_crc_update(0xFFFFu, p, n);
}

/* ---- A2-1373/A2-1477: the A2Pico2 SmartPort ROM ----------------------------
 *
 * The bench A2Pico2 (A2retroNET-Link firmware) is a SmartPort card whose ROM
 * page is not the softSP layout. Its page's CRC-16/CCITT-FALSE is $B67E (the
 * same CRC `lsslot -v` prints), and a page carrying an "A2Pico" or "A2retro"
 * ASCII tag is accepted as well (the open firmware's own banner strings).
 * Pure: the page is the only input, and every read is a plain read of the
 * card's own $Cn00-$CnFF ROM. */
#define LSS_A2PICO2_CRC 0xB67Eu

__attribute__((noinline, used))
static int lss_a2pico2(const volatile unsigned char *page)
{
    static const char *const tags[] = { "A2Pico", "A2retro" };
    unsigned k;

    if (lss_crc16(page, 256) == LSS_A2PICO2_CRC)
        return 1;
    for (k = 0; k < sizeof tags / sizeof tags[0]; k++) {
        const char *tag = tags[k];
        unsigned len = 0, i;

        while (tag[len])
            len++;
        for (i = 0; i + len <= 256; i++) {
            unsigned j;

            for (j = 0; j < len; j++)
                if (page[i + j] != (unsigned char)tag[j])
                    break;
            if (j == len)
                return 1;
        }
    }
    return 0;
}

/* ---- A2-4041/A2-4044: the RamFactor / Slinky Memory Expansion page -----
 *
 * The bench A2Heaven RamFactor 8M is a SmartPort-family card
 * ($Cn01/$Cn03/$Cn05/$Cn07 = $20 $00 $03 $00) in BOTH DIP-1 positions
 * (captured on development hardware Slot 7, 2026-12-28; $FC/$FD = $00 in both):
 *   DIP-1 OFF (Slinky):    $FA=$AE $FB=$01 $FE=$4F $FF=$DB, CRC-16 $945A
 *   DIP-1 ON  (AE 1.04):   $FA=$11 $FB=$01 $FE=$4F $FF=$4E, CRC-16 $853F
 * lss_ramfactor returns 0 = none, 1 = Slinky (DIP-1 OFF), 2 = AE 1.04
 * (DIP-1 ON).  Every read here is a plain read of the card's own
 * $Cn00-$CnFF ROM page: no register in the $C080 + slot*16 window is read
 * or written, so an active RAM disk / Slinky pointer is never disturbed.
 * A generic SmartPort page, a SoftSP page, and the A2Pico2 page (CRC
 * $B67E / tags) do not match.  Pure: the page is the only input. */
#define LSS_RAMFACTOR_CRC 0x945Au        /* DIP-1 OFF (Slinky) */
#define LSS_RAMFACTOR_AE_CRC 0x853Fu     /* DIP-1 ON (AE 1.04) */
#define LSS_RAMFACTOR_NONE 0
#define LSS_RAMFACTOR_SLINKY 1
#define LSS_RAMFACTOR_AE 2

__attribute__((noinline, used))
static int lss_ramfactor(const volatile unsigned char *page)
{
    unsigned crc;

    if (page[0x01] != 0x20 || page[0x03] != 0x00 || page[0x05] != 0x03 ||
        page[0x07] != 0x00)
        return 0;
    if (lss_softsp(page) || lss_a2pico2(page))
        return 0;
    if (page[0xFA] == 0x11 && page[0xFB] == 0x01 && page[0xFE] == 0x4F &&
        page[0xFF] == 0x4E)
        return LSS_RAMFACTOR_AE;
    if (page[0xFA] == 0xAE && page[0xFB] == 0x01 && page[0xFE] == 0x4F)
        return LSS_RAMFACTOR_SLINKY;
    crc = lss_crc16(page, 256);
    if (crc == LSS_RAMFACTOR_AE_CRC)
        return LSS_RAMFACTOR_AE;
    return crc == LSS_RAMFACTOR_CRC ? LSS_RAMFACTOR_SLINKY : 0;
}

/* ---- A2-3775: read-only WPU detection and dynamic CAPS decode -----------
 *
 * The WPU (Wozix Peripheral Unit) slot window is $C080 + slot*16, the same
 * 16 bytes as the other slot cards.  Three read-only profiles can answer
 * there (gh#16):
 *
 *   slot-1 fast  ID0='W' ID1='P' SLOT=1 CAPS  (wpu_a2pico2_slot1_fast.h)
 *   framed v1    ID0='W' ID1='P' ABI=0x0001 (wpu_abi.h)
 *   MMIO v1      ID0='W' ID1=0x80/0x81      (wpu_mmio.h)
 *
 * lss_wpu_probe reads only offsets 0..3 (2 reads for MMIO, 4 for framed/fast,
 * 1 when byte 0 is not 'W').  It never writes and has no write hook.  The
 * capability names are decoded from the byte actually read from the fast
 * plane's CAPS register, not from a fixed 0x1F assumption; unknown bits are
 * reported as +xx.  Bit 5 (runtime) is frozen by the Slot-1 runtime ABI v1
 * (gh#17) and is named as soon as a future firmware advertises it.
 *
 * The caller must not call this for a slot whose +5 is the A2CoGS ID $A2:
 * on a CoGS +0 is the DATA FIFO and must never be read. */
#define LSS_WPU_NONE        0u
#define LSS_WPU_SLOT1_FAST  1u
#define LSS_WPU_FRAMED_V1   2u
#define LSS_WPU_MMIO_V1     3u

#define LSS_WPU_ID0         0x57u /* 'W' */
#define LSS_WPU_ID1         0x50u /* 'P' */
#define LSS_WPU_ABI_V1      0x0001u
#define LSS_WPU_MMIO_READY  0x80u
#define LSS_WPU_MMIO_ERR    0x01u

#define LSS_WPU_CAP_MAILBOX 0x01u
#define LSS_WPU_CAP_FIFO    0x02u
#define LSS_WPU_CAP_CRC32   0x04u
#define LSS_WPU_CAP_SHA256  0x08u
#define LSS_WPU_CAP_STREAM  0x10u
#define LSS_WPU_CAP_RUNTIME 0x20u

/* The read hook: overridden by the host fixture to model and log the bus. */
#ifndef LSS_WPU_RD
#define LSS_WPU_RD(io, r) ((io)[(r)])
#endif

static inline const char *lss_wpu_name(unsigned profile)
{
    switch (profile) {
    case LSS_WPU_SLOT1_FAST: return "WPU (slot-1 fast)";
    case LSS_WPU_FRAMED_V1:  return "WPU (framed v1)";
    case LSS_WPU_MMIO_V1:    return "WPU (MMIO v1)";
    default:                 return "none";
    }
}

static inline const char *lss_wpu_profile(unsigned profile)
{
    switch (profile) {
    case LSS_WPU_SLOT1_FAST: return "slot-1 fast";
    case LSS_WPU_FRAMED_V1:  return "framed v1";
    case LSS_WPU_MMIO_V1:    return "MMIO v1";
    default:                 return "none";
    }
}

/* Pure decision from the four bytes offsets 0..3 could return.  Fast slot-1
 * needs slot 1 and its SLOT byte 1; ABI 0x0001's bytes are 01 00, so b3 is
 * nonzero only on the fast plane (CAPS).  Framed v1 accepts only ABI 1;
 * MMIO v1 accepts READY with at most ERR, as wpu_profile.h specifies. */
static inline unsigned lss_wpu_classify(unsigned char b0, unsigned char b1,
                                        unsigned char b2, unsigned char b3,
                                        unsigned slot, unsigned char *caps)
{
    if (caps)
        *caps = 0;
    if (b0 != LSS_WPU_ID0)
        return LSS_WPU_NONE;
    if (b1 == LSS_WPU_ID1) {
        if (slot == 1u && b2 == 0x01u && b3 != 0x00u) {
            if (caps)
                *caps = b3;
            return LSS_WPU_SLOT1_FAST;
        }
        if (((unsigned)b2 | ((unsigned)b3 << 8)) == LSS_WPU_ABI_V1)
            return LSS_WPU_FRAMED_V1;
        return LSS_WPU_NONE;
    }
    if (b1 == LSS_WPU_MMIO_READY ||
        b1 == (LSS_WPU_MMIO_READY | LSS_WPU_MMIO_ERR))
        return LSS_WPU_MMIO_V1;
    return LSS_WPU_NONE;
}

/* Read-only bus probe: never writes, reads the minimum offsets. */
static inline unsigned lss_wpu_probe(volatile unsigned char *io,
                                     unsigned slot, unsigned char *caps)
{
    unsigned char b0, b1, b2 = 0, b3 = 0;

    if (caps)
        *caps = 0;
    if (!io)
        return LSS_WPU_NONE;
    b0 = (unsigned char)LSS_WPU_RD(io, 0);
    if (b0 != LSS_WPU_ID0)
        return LSS_WPU_NONE;
    b1 = (unsigned char)LSS_WPU_RD(io, 1);
    if (b1 == LSS_WPU_ID1) {
        b2 = (unsigned char)LSS_WPU_RD(io, 2);
        b3 = (unsigned char)LSS_WPU_RD(io, 3);
    }
    return lss_wpu_classify(b0, b1, b2, b3, slot, caps);
}

struct lss_wpu_cap_bit {
    unsigned char bit;
    const char *name;
};

static const struct lss_wpu_cap_bit lss_wpu_cap_bits[] = {
    { LSS_WPU_CAP_MAILBOX, "mailbox" },
    { LSS_WPU_CAP_FIFO,    "fifo" },
    { LSS_WPU_CAP_CRC32,   "crc32" },
    { LSS_WPU_CAP_SHA256,  "sha256" },
    { LSS_WPU_CAP_STREAM,  "stream" },
    { LSS_WPU_CAP_RUNTIME, "runtime" },
};

#define LSS_WPU_NCAPS ((unsigned)(sizeof lss_wpu_cap_bits / sizeof lss_wpu_cap_bits[0]))

static inline unsigned lss_wpu_text_cat(char *out, unsigned cap, unsigned n,
                                        const char *s)
{
    if (!out || cap == 0)
        return 0;
    if (n >= cap)
        n = cap - 1;
    while (n + 1 < cap && *s)
        out[n++] = *s++;
    out[n] = '\0';
    return n;
}

/* Dynamic CAPS text: every set named bit in table order, unknown bits as
 * +xx, and "none" for 0.  Bounded-buffer safe; returns the length. */
static inline unsigned lss_wpu_caps_text(unsigned char caps, char *out,
                                         unsigned cap)
{
    static const char hex[] = "0123456789abcdef";
    unsigned char known = 0, extra;
    char tail[8];
    unsigned i, n = 0, t = 0;
    int first = 1;

    if (!out || cap == 0)
        return 0;
    out[0] = '\0';
    for (i = 0; i < LSS_WPU_NCAPS; i++) {
        if ((caps & lss_wpu_cap_bits[i].bit) == 0)
            continue;
        if (!first)
            n = lss_wpu_text_cat(out, cap, n, ",");
        n = lss_wpu_text_cat(out, cap, n, lss_wpu_cap_bits[i].name);
        known |= lss_wpu_cap_bits[i].bit;
        first = 0;
    }
    extra = (unsigned char)(caps & ~known);
    if (extra) {
        if (!first)
            tail[t++] = ',';
        tail[t++] = '+';
        tail[t++] = hex[(extra >> 4) & 0x0Fu];
        tail[t++] = hex[extra & 0x0Fu];
        tail[t] = '\0';
        n = lss_wpu_text_cat(out, cap, n, tail);
        first = 0;
    }
    if (first)
        n = lss_wpu_text_cat(out, cap, n, "none");
    return n;
}

/* The named //e softswitches in the $C011-$C01F status page, in address
 * order. `bit` is the status bit and 1 means "selected" for every one of
 * them; the addresses follow the lab's own probes (RD80STORE = $C018 etc.).
 * LCBANK2 and LCRAM are bit 7 of $C011 and $C012 respectively. */
struct lss_sw {
    unsigned char addr;                 /* low byte: $11 .. $1F */
    unsigned char bit;
    const char *name;
};

static const struct lss_sw lss_switches[] = {
    { 0x11, 0x80, "LCBANK2" },
    { 0x12, 0x80, "LCRAM"   },
    { 0x13, 0x80, "RAMRD"   },
    { 0x14, 0x80, "RAMWRT"  },
    { 0x16, 0x80, "ALTZP"   },
    { 0x18, 0x80, "80STORE" },
    { 0x1A, 0x80, "TEXT"    },
    { 0x1B, 0x80, "MIXED"   },
    { 0x1C, 0x80, "PAGE2"   },
    { 0x1D, 0x80, "HIRES"   },
    { 0x1E, 0x80, "ALTCHAR" },
    { 0x1F, 0x80, "80COL"   },
};

#define LSS_NSWITCH ((int)(sizeof lss_switches / sizeof lss_switches[0]))

/* One named switch out of a page read from $C011 (sw[0] = $C011). */
static inline int lss_switch_on(const unsigned char *sw, int i)
{
    if (!sw || i < 0 || i >= LSS_NSWITCH)
        return 0;
    return (sw[lss_switches[i].addr - 0x11] & lss_switches[i].bit) != 0;
}

#endif

/* slot_sig.h -- clean-room Apple II slot-card signature registry (A2-1477).
 *
 * One small table shared by `lsslot` (full names, per-slot detail) and the
 * `top -c` Slots: row (compact names).  Everything here is either a pure
 * function of bytes the caller already read or a probe whose bus access is
 * injected (SLOT_SIG_NSC_RD), so the host fixture drives every class without
 * a card or a guest.
 *
 * Sources (public, all read-only):
 *   - Apple II Tech Note #8, "Pascal 1.1 Firmware Protocol": the card
 *     signature bytes $Cn01/$Cn03/$Cn05/$Cn07/$Cn0B/$Cn0C.  The generic
 *     firmware family is $Cn05=$38 $Cn07=$18 $Cn0B=$01 with $Cn0C naming the
 *     card ($31 Super Serial Card, $20 mouse, $10/$11 parallel printer); any
 *     other $Cn0C is "Pascal firmware".  The ProDOS block family is
 *     $Cn01=$20 $Cn03=$00 $Cn05=$03, with $Cn07=$00 (block/SmartPort) and
 *     $Cn07=$3C (Disk II 5.25" controller); $Cn07=$03 is the character-device
 *     form the ProDOS 8 Technical Reference Manual documents.
 *   - WIZnet W5100 datasheet: MR/IDM_AR0/IDM_AR1/IDM_DR at the slot's
 *     device-select page +4..+7, RTR reset $07D0, RCR reset $08 (lss_w5100).
 *   - Signetics/Philips 6522 VIA datasheet: T1L-L is a latch, the IER reads
 *     back enabled bits with bit 7 set (lss_via).
 *   - Dallas DS1216E "SmartWatch" datasheet (the No-Slot Clock family,
 *     including the ROMXe's clock): a read with A2 high resets the pattern
 *     pointer; the next 64 reads carry the pattern bit on A0, LSB first, and
 *     the 64 after that shift the clock out on D0, LSB first, as eight BCD
 *     registers (hundredths, seconds, minutes, hours, day-of-week, date,
 *     month, year).
 *   - A2Pico/A2retroNET open firmware: the ROM tail's "6ASoftSP" tag (A2-934)
 *     and the A2Pico2 SmartPort page (A2-1373, lsslot_core.h).
 *   - A2CoGS Technical Reference: ID $A2 at +5, VERSION +6, STATUS +1
 *     (read-only; +0 is the FIFO and is never touched).
 *
 * "VidHD" is deliberately absent: it is a transparent video card with no
 * published ROM/register signature, so there is nothing safe to probe and no
 * name to print.  A vendor spec is needed before it can join this table.
 */
#ifndef SLOT_SIG_H
#define SLOT_SIG_H

#include <stdint.h>

/* ---- registry ids ------------------------------------------------------- */

#define SLOT_SIG_NONE      0
#define SLOT_SIG_SMARTPORT 1
#define SLOT_SIG_DISKII    2
#define SLOT_SIG_PRODOSBLK 3
#define SLOT_SIG_SSC       4
#define SLOT_SIG_MOUSE     5
#define SLOT_SIG_PRINTER   6
#define SLOT_SIG_PASCAL    7
#define SLOT_SIG_A2PICO    8   /* softSP firmware, incl. A2Pico2 (A2-1373) */
#define SLOT_SIG_COGS      9   /* A2CoGS coprocessor */
#define SLOT_SIG_W5100     10  /* WIZnet W5100: Uthernet II / A2retroNET */
#define SLOT_SIG_MB        11  /* 6522 VIA: Mockingboard / A2FPGA virtual MB */
#define SLOT_SIG_NSC       12  /* Dallas DS1216E No-Slot Clock (ROMXe clock) */
#define SLOT_SIG_RAMFACTOR 13  /* AE RamFactor / Slinky Memory Expansion (SmartPort family) */

/* The compact names the `top -c` Slots: row uses for the kernel's published
 * slot classes (0 none; 1 CoGS, 2 W5100, 3 NSC in kstat.h).  Kept as macros
 * so a translation unit that only needs the row does not pull in the table. */
#define SLOT_SIG_HW_COGS   "A2CoGS"
#define SLOT_SIG_HW_W5100  "W5100"
#define SLOT_SIG_HW_NSC    "NSClock"

/* The full name for a class.  The existing lsslot names are unchanged. */
static inline const char *slot_sig_name(unsigned id)
{
    switch (id) {
    case SLOT_SIG_SMARTPORT: return "SmartPort";
    case SLOT_SIG_DISKII:    return "Disk II";
    case SLOT_SIG_PRODOSBLK: return "ProDOS block";
    case SLOT_SIG_SSC:       return "Super Serial Card";
    case SLOT_SIG_MOUSE:     return "mouse";
    case SLOT_SIG_PRINTER:   return "printer";
    case SLOT_SIG_PASCAL:    return "Pascal firmware";
    case SLOT_SIG_A2PICO:    return "A2Pico softSP";
    case SLOT_SIG_COGS:      return "A2CoGS";
    case SLOT_SIG_W5100:     return "Uthernet II (W5100)";
    case SLOT_SIG_MB:        return "Mockingboard";
    case SLOT_SIG_NSC:       return "No-Slot Clock (DS1216E)";
    case SLOT_SIG_RAMFACTOR: return "RamFactor (Slinky)";
    default:                 return "none";
    }
}

/* ---- $Cn01/$Cn03/$Cn05/$Cn07/$Cn0B/$Cn0C firmware IDs ------------------- */

/* Classify one slot from its signature bytes.  The caller reads $Cn05/$Cn07/
 * $Cn0B/$Cn0C first (side-effect-free on every documented card); $Cn01/$Cn03
 * exist only for the block-device family and may be read once $Cn05/$Cn07
 * already match it.  Pure, so the host fixture holds the whole table. */
static inline unsigned slot_sig_classify(uint8_t b01, uint8_t b03, uint8_t b05,
                                         uint8_t b07, uint8_t b0b, uint8_t b0c)
{
    /* Tech Note #8 generic firmware family. */
    static const struct {
        uint8_t b0c;
        uint8_t id;
    } fw[] = {
        { 0x31, SLOT_SIG_SSC },        /* Super Serial Card (6551) */
        { 0x20, SLOT_SIG_MOUSE },      /* AppleMouse II */
        { 0x10, SLOT_SIG_PRINTER },    /* parallel printer card */
        { 0x11, SLOT_SIG_PRINTER },    /* parallel printer card, second id */
    };
    unsigned i;

    if (b05 == 0x38 && b07 == 0x18 && b0b == 0x01) {
        for (i = 0; i < sizeof fw / sizeof fw[0]; i++)
            if (fw[i].b0c == b0c)
                return fw[i].id;
        return SLOT_SIG_PASCAL;
    }

    /* ProDOS block-device family. */
    if (b05 == 0x03 && b03 == 0x00 && b01 == 0x20) {
        if (b07 == 0x00 || b07 == 0x03)
            return SLOT_SIG_SMARTPORT;
        if (b07 == 0x3C)
            return SLOT_SIG_DISKII;
        return SLOT_SIG_PRODOSBLK;
    }
    return SLOT_SIG_NONE;
}

/* ---- A2Pico softSP tag -------------------------------------------------- */

/* The A2Pico ROM's tail carries "6ASoftSP"; the tag itself is "SoftSP"
 * (A2-934).  Only the card's own $Cn00-$CnFF page is read. */
static inline int slot_sig_softsp(const volatile unsigned char *page)
{
    static const char tag[] = "SoftSP";
    unsigned i, k = 0;

    for (i = 8; i < 256; i++) {
        unsigned char c = page[i];

        if (c == (unsigned char)tag[k]) {
            if (++k == 6)
                return 1;
        } else {
            k = (c == (unsigned char)tag[0]) ? 1 : 0;
        }
    }
    return 0;
}

/* ---- A2CoGS register signature ------------------------------------------ */

#define SLOT_SIG_COGS_ID    0xA2
#define SLOT_SIG_COGS_OFF_ID 5
#define SLOT_SIG_COGS_OFF_VER 6
#define SLOT_SIG_COGS_OFF_STA 1

/* The A2CoGS Technical Reference says a card answers with ID $A2; VERSION is
 * a real revision (never $00/$FF, never the ID) and STATUS is not $FF. */
static inline int slot_sig_cogs_ok(uint8_t id, uint8_t version, uint8_t status)
{
    return id == SLOT_SIG_COGS_ID && version != 0x00 && version != 0xFF &&
           version != SLOT_SIG_COGS_ID && status != 0xFF;
}

/* n samples of (id, version, status): every one passes and VERSION is steady.
 * A floating or stuck bus fails on the ID; a W5100 answers its AR0 high byte
 * at +5, not $A2. */
static inline int slot_sig_cogs_samples(const uint8_t *id, const uint8_t *version,
                                        const uint8_t *status, int n)
{
    int i;

    if (n <= 0 || !id || !version || !status)
        return 0;
    for (i = 0; i < n; i++)
        if (!slot_sig_cogs_ok(id[i], version[i], status[i]) || version[i] != version[0])
            return 0;
    return 1;
}

/* ---- No-Slot Clock (DS1216E) -------------------------------------------- */

/* The read hook: overridden by the host fixture to model the chip. */
#ifndef SLOT_SIG_NSC_RD
#define SLOT_SIG_NSC_RD(addr) (*(volatile unsigned char *)(uintptr_t)(addr))
#endif

#define SLOT_SIG_NSC_RESET 0xC304u
#define SLOT_SIG_NSC_BIT   0xC300u

static inline int slot_sig_bcd_ok(uint8_t v)
{
    return (v >> 4) <= 9u && (v & 0x0Fu) <= 9u;
}

static inline unsigned slot_sig_bcd(uint8_t v)
{
    return (unsigned)(v >> 4) * 10u + (unsigned)(v & 0x0Fu);
}

/* The eight BCD registers the chip shifts out, validated the way the kernel's
 * nsc.drv reads them: a bus with no chip answers with the ROM's own bit,
 * which almost never passes all range checks. */
static inline int slot_sig_nsc_valid(const uint8_t r[8])
{
    unsigned h;

    if (!slot_sig_bcd_ok(r[0]) || !slot_sig_bcd_ok(r[1]) || !slot_sig_bcd_ok(r[2]))
        return 0;
    if (slot_sig_bcd(r[1]) > 59u || slot_sig_bcd(r[2]) > 59u)
        return 0;
    if (r[3] & 0x80u) {                     /* 12-hour mode: bit 5 = PM */
        if (!slot_sig_bcd_ok((uint8_t)(r[3] & 0x1Fu)))
            return 0;
        h = slot_sig_bcd((uint8_t)(r[3] & 0x1Fu));
        if (h < 1u || h > 12u)
            return 0;
    } else {
        if (!slot_sig_bcd_ok(r[3]))
            return 0;
        h = slot_sig_bcd(r[3]);
        if (h > 23u)
            return 0;
    }
    if (r[4] < 1u || r[4] > 7u)             /* day of week: 1..7 */
        return 0;
    if (!slot_sig_bcd_ok(r[5]) || slot_sig_bcd(r[5]) < 1u || slot_sig_bcd(r[5]) > 31u)
        return 0;
    if (!slot_sig_bcd_ok(r[6]) || slot_sig_bcd(r[6]) < 1u || slot_sig_bcd(r[6]) > 12u)
        return 0;
    if (!slot_sig_bcd_ok(r[7]))
        return 0;
    return 1;
}

/* Run the datasheet sequence and return 1 (with reg[] filled) when the chip
 * answered and the registers are in range.  The pattern is fixed; every read
 * is injected through SLOT_SIG_NSC_RD, so the host fixture sees each address
 * and can model a chip, a bare ROM, or a dead bus. */
static inline int slot_sig_nsc(uint8_t reg[8])
{
    static const uint8_t pat[8] = { 0xC5, 0x3A, 0xA3, 0x5C, 0xC5, 0x3A, 0xA3, 0x5C };
    int i;

    (void)SLOT_SIG_NSC_RD(SLOT_SIG_NSC_RESET);
    for (i = 0; i < 64; i++)
        (void)SLOT_SIG_NSC_RD(SLOT_SIG_NSC_BIT + ((pat[i >> 3] >> (i & 7)) & 1u));
    for (i = 0; i < 8; i++)
        reg[i] = 0;
    for (i = 0; i < 64; i++) {
        unsigned char v = SLOT_SIG_NSC_RD(SLOT_SIG_NSC_BIT);
        reg[i >> 3] = (uint8_t)(reg[i >> 3] | ((v & 1u) << (i & 7)));
    }
    return slot_sig_nsc_valid(reg);
}

#endif /* SLOT_SIG_H */

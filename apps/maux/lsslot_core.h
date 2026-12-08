/* lsslot_core.h -- pure C slot-ROM signature decoding (A2-648).
 *
 * Faithful to apps/ramworks/hwprobe.s's documented scan (the same values the
 * commissioning runbook describes), which reads only side-effect-free offsets
 * first and touches $Cn01/$Cn03 only for the Disk II/SmartPort pattern.
 * Host-testable: the decision table is a pure function of the four bytes. */
#ifndef LSSLOT_CORE_H
#define LSSLOT_CORE_H

#include <stdint.h>

#define LSS_NONE      0
#define LSS_SMARTPORT 1
#define LSS_DISKII    2
#define LSS_PRODOSBLK 3
#define LSS_SSC       4
#define LSS_MOUSE     5
#define LSS_PRINTER   6
#define LSS_PASCAL    7

static inline const char *lss_name(unsigned type)
{
    switch (type) {
    case LSS_SMARTPORT: return "SmartPort";
    case LSS_DISKII:    return "Disk II";
    case LSS_PRODOSBLK: return "ProDOS block";
    case LSS_SSC:       return "Super Serial Card";
    case LSS_MOUSE:     return "mouse";
    case LSS_PRINTER:   return "printer";
    case LSS_PASCAL:    return "Pascal firmware";
    default:            return "none";
    }
}

/* Classify one slot from its ROM bytes. b01/b03 are used only after the
 * side-effect-free pattern matched (see hwprobe.s's ordering note). */
static inline unsigned lss_classify(uint8_t b01, uint8_t b03, uint8_t b05, uint8_t b07, uint8_t b0b, uint8_t b0c)
{
    if (b05 == 0x38 && b07 == 0x18 && b0b == 0x01) {
        if (b0c == 0x31) return LSS_SSC;
        if (b0c == 0x20) return LSS_MOUSE;
        if (b0c == 0x10 || b0c == 0x11) return LSS_PRINTER;
        return LSS_PASCAL;
    }
    if (b05 == 0x03 && (b07 == 0x00 || b07 == 0x3C) && b03 == 0x00 && b01 == 0x20)
        return (b07 == 0x00) ? LSS_SMARTPORT : LSS_DISKII;
    return LSS_NONE;
}

/* $FBB3/$FBC0 = the //e ROM bytes: $06 and $E0 are the enhanced pair. */
static inline const char *lss_rom(uint8_t fbb3, uint8_t fbc0)
{
    if (fbb3 == 0x06 && fbc0 == 0xE0) return "IIe enhanced";
    if (fbb3 == 0x06) return "IIe (unenhanced)";
    if (fbb3 == 0xEA && fbc0 == 0x00) return "IIe (enhanced, EA/00 pair)";
    return "unknown";
}

#endif

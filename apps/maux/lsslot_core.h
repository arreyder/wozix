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

/* ---- A2-894: lsslot -v helpers -----------------------------------------
 * CRC-16/CCITT-FALSE (poly $1021, init $FFFF, no reflection, no final xor)
 * over a bus page. The pointer is volatile and the loop only reads, so it is
 * safe over ROM and slot-ROM space; the host test uses the same function on a
 * plain buffer ("123456789" must give $29B1, the standard check value). */
static inline unsigned lss_crc_update(unsigned crc, const volatile unsigned char *p, int n)
{
    int i, b;
    for (i = 0; i < n; i++) {
        crc ^= (unsigned)p[i] << 8;
        for (b = 0; b < 8; b++)
            crc = (crc & 0x8000u) ? ((crc << 1) ^ 0x1021u) : (crc << 1);
        crc &= 0xFFFFu;
    }
    return crc;
}

static inline unsigned lss_crc16(const volatile unsigned char *p, int n)
{
    return lss_crc_update(0xFFFFu, p, n);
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

/* lsslot -- what is in each Apple II slot (A2-648).
 *
 * Reads $C100-$C7FF the way the lab's hwprobe.s does: the side-effect-free
 * offsets ($Cn05/$Cn07/$Cn0B/$Cn0C) first, $Cn03/$Cn01 only when the
 * Disk II/SmartPort pattern already matched, $C3xx skipped when the internal
 * 80-column ROM is mapped there ($C017 bit 7 clear), and BIT $CFFF
 * (CLRROM) after the scan so a $C800 expansion ROM is not left selected.
 * CPU type is the build's requirement (maux is 65C02-only); the ROM byte pair
 * and the RamWorks bank count come from $FBB3/$FBC0 and SYS_KSTAT.
 *
 *   lsslot [-v]
 *
 * -v (A2-894) adds read-only detail after each line: the motherboard ROM
 * CRC-16 ($D000-$FFFF) and $FBBF, each populated slot's $Cn00-$CnFF ROM
 * CRC-16, the live $C011-$C01F softswitch page, and a SmartPort signature
 * summary. The default output is unchanged, byte for byte.
 *
 * A2-934: a SmartPort card whose ROM page carries "SoftSP" is the A2Pico softSP ("slot 5
 * SmartPort (A2Pico softSP)"), and a Uthernet II (a WIZnet W5100: no ROM, four registers at
 * $C080 + 16 * slot + 4 to + 7) is found by its registers, in the slots whose ROM was not
 * recognised -- slot 3 included, where the //e's internal 80-column ROM hides whatever is
 * plugged in. The probe is lss_w5100 in lsslot_core.h: six writes to +4 to +6, put back.
 * -v adds the card's registers and softSP's entry points.
 *
 * A2-1250: a card with no ROM at all -- the Slot 4 A2FPGA Multicard (HD Video +
 * Mockingboard) the physical //e carries -- is probed for a 6522 VIA next, with the T1L-L
 * latch echo the kernel's own TIMER_PRB_MB uses (lss_via, on the card's own $Cn00 page).
 * That probe is safe: it never reads T1C-L (the kernel's 60 Hz IRQ ack) and never writes
 * T1C-H (which would restart the counter), so neither the timer nor the AY sound state is
 * touched. Slots whose ROM matched, one the W5100 probe claimed, and slot 3 with its
 * internal 80-column ROM are never poked (lss_wants_via).
 *
 * A2-1477: the class table and names come from the shared clean-room registry
 * (slot_sig.h).  The same scan names the A2CoGS (ID $A2 at +5, VERSION +6, STATUS +1,
 * DATA never read) and the A2Pico2 (CRC $B67E or an A2Pico/A2retro tag), and -v adds
 * the No-Slot Clock (DS1216E) read through the documented pattern, printed only when a
 * chip answers.
 *
 * A2-4041/A2-4044: a SmartPort card whose ROM page carries the RamFactor
 * markers for DIP-1 OFF ($FA=$AE $FB=$01 $FE=$4F, CRC $945A, printed
 * "RamFactor (Slinky)") or DIP-1 ON AE 1.04 ($FA=$11 $FB=$01 $FE=$4F
 * $FF=$4E, CRC $853F, printed "RamFactor (AE 1.04)") is recognised by pure
 * ROM reads only (lss_ramfactor): the $C080 + slot*16 register window is
 * never read or written for it.
 *
 * A2-3775: a ROM-less slot is probed for a WPU read-only (ID bytes at +0..+3,
 * no register writes) after the A2CoGS +5 ID guard. The A2CoGS ID $A2 at +5
 * skips the WPU/W5100/VIA probes because +0 is the CoGS DATA FIFO. -v decodes
 * the fast plane's CAPS register dynamically (named bits; unknown bits +xx).
 *
 * 0 kernel bytes: a userland probe of documented soft switches. */

#include "cli_help.h"
#include <string.h>

#include <kstat.h>

#include "lsslot_core.h"
#define TF_BUFFERED   /* A2-1921: stage fd 1 and write once per line, not once per piece */
#include "tinyfmt.h"

extern void lss_read_page(unsigned char page);
extern unsigned char lss_page[256];

/* CRC work runs with the normal interrupt state and LC mapping. */
__attribute__((noinline, used))
unsigned lss_rom_crc(void)
{
    unsigned page, crc = 0xFFFF;
    for (page = 0xD0; page <= 0xFF; ++page) {
        lss_read_page((unsigned char)page);
        crc = lss_crc_update(crc, lss_page, 256);
    }
    return crc;
}

#ifdef LSS_HOST
/* A2-1921 host harness (apps/maux/lsslot_out_host_test.c): the bus is the
 * harness's lss_host_mem, so the whole scan runs on the host.  The guest
 * build keeps the real soft switches and slot space. */
extern unsigned char lss_host_mem[0x10000];
#define LSS_PTR(addr) ((volatile unsigned char *)&lss_host_mem[addr])
#define C017      lss_host_mem[0xC017]
#define CLRROM    lss_host_mem[0xCFFF]
#define INTC3ROM  lss_host_mem[0xC00A]
#define SLOTC3ROM lss_host_mem[0xC00B]
#else
#define LSS_PTR(addr) ((volatile unsigned char *)(addr))
#define C017 (*(volatile unsigned char *)0xC017)
#define CLRROM (*(volatile unsigned char *)0xCFFF)
#define INTC3ROM  (*(volatile unsigned char *)0xC00Au)
#define SLOTC3ROM (*(volatile unsigned char *)0xC00Bu)
#endif

/* One pure bus read: the value is returned, nothing is written back. The
 * A2-657 audit found `p[x] = p[x]` here, which the compiler faithfully
 * turned into LDA+STA pairs -- store cycles to slot ROM space. */
static unsigned char slot_rd(volatile unsigned char *p, unsigned off)
{
    return p[off];
}

static void hex16(int fd, unsigned v)
{
    tf_hex8u(fd, (v >> 8) & 0xFFu);
    tf_hex8u(fd, v & 0xFFu);
}

static void dec2(int fd, unsigned v)
{
    tf_putc(fd, (char)('0' + (v / 10u) % 10u));
    tf_putc(fd, (char)('0' + v % 10u));
}

/* A2-1477 (A2-1373): the A2CoGS registers. Every read has a constant address in its
 * instruction: DATA (+0) pops the card's FIFO, so it is never read, and an indexed or
 * computed access could touch it on a page-cross dummy read. php/plp keep the flags. */
#define COGS_R(h) case 0x##h: __asm__ volatile("php\n\tlda $C0" #h "\n\tplp" : "=a"(v) :: "memory"); break;
#define COGS_SLOT(x) COGS_R(x##1) COGS_R(x##5) COGS_R(x##6)

static unsigned char cogs_rd(unsigned char slot, unsigned char reg)
{
#ifdef LSS_HOST
    return lss_host_mem[0xC080u + ((unsigned)slot << 4) + reg];
#else
    unsigned char v = 0;

    switch ((unsigned char)(0x80 + (slot << 4) + reg)) {
    COGS_SLOT(9) COGS_SLOT(A) COGS_SLOT(B) COGS_SLOT(C)
    COGS_SLOT(D) COGS_SLOT(E) COGS_SLOT(F)
    }
    return v;
#endif
}

/* cogs.drv's presence test: eight samples of ID/VERSION/STATUS, reads +1/+5/+6 only.
 * The decision itself is slot_sig_cogs_samples (slot_sig.h), host-tested. */
static int cogs_present(unsigned char slot, unsigned char *id0,
                        unsigned char *ver0, unsigned char *sta0)
{
    unsigned char id[8], ver[8], sta[8];
    int i;

    for (i = 0; i < 8; i++) {
        id[i] = cogs_rd(slot, SLOT_SIG_COGS_OFF_ID);
        ver[i] = cogs_rd(slot, SLOT_SIG_COGS_OFF_VER);
        sta[i] = cogs_rd(slot, SLOT_SIG_COGS_OFF_STA);
    }
    if (id0) *id0 = id[0];
    if (ver0) *ver0 = ver[0];
    if (sta0) *sta0 = sta[0];
    return slot_sig_cogs_samples(id, ver, sta, 8);
}

/* A2-1477: the No-Slot Clock under the CD ROM (DS1216E). Documented softswitches only:
 * $C00A selects the internal $C3xx ROM (the chip's socket), and $C00B puts slot 3's
 * own ROM back when that was the selected one. The 128 reads are the chip's own
 * protocol; a bus without a chip answers with the ROM's bit and fails the BCD checks. */

static int nsc_read_clock(unsigned char reg[8])
{
#ifdef LSS_HOST
    (void)reg;
    return 0;                   /* the mock bus has no No-Slot Clock */
#else
    unsigned char had_slot3 = C017;
    int ok;

    INTC3ROM = 0;
    ok = slot_sig_nsc(reg);
    if (had_slot3 & 0x80u)
        SLOTC3ROM = 0;
    return ok;
#endif
}

/* A2-894: the live $C011-$C01F page, named. Two lines keep it readable on a
 * 40-column console as well as an 80-column one. */
static void sw_summary(const unsigned char *sw)
{
    int i, half = LSS_NSWITCH / 2;

    tf_puts(1, "sw raw   C011-1F");
    for (i = 0; i < 15; i++) {
        tf_putc(1, ' ');
        tf_hex8u(1, sw[i]);
    }
    tf_nl(1);
    for (i = 0; i < LSS_NSWITCH; i++) {
        if (i == 0)
            tf_puts(1, "switches ");
        else if (i == half)
            tf_puts(1, "switches ");
        else
            tf_putc(1, ' ');
        tf_puts(1, lss_switches[i].name);
        tf_putc(1, '=');
        tf_u32(1, (unsigned long)lss_switch_on(sw, i));
        if (i == LSS_NSWITCH - 1 || i == half - 1)
            tf_nl(1);
    }
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: lsslot [-v]\n");
        return 0;
    }
    unsigned slot;
    unsigned char id, revision, model;
    int verbose = 0, i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            verbose = 1;
        } else {
            tf_puts(2, "usage: lsslot [-v]\n");
            return 2;
        }
    }

    lss_read_page(0xFB);
    id = lss_page[0xB3];
    revision = lss_page[0xC0];
    model = lss_page[0xBF];
    tf_puts(1, "CPU      65C02\n");
    tf_puts(1, "ROM      ");
    tf_puts(1, lss_rom(id, revision));
    tf_puts(1, " ($FBB3=");
    tf_hex8u(1, id);
    tf_puts(1, " $FBC0=");
    tf_hex8u(1, revision);
    tf_puts(1, ")\n");
    if (verbose) {
        tf_puts(1, "rom crc  D000-FFFF ");
        hex16(1, lss_rom_crc());
        tf_puts(1, " (CRC-16/CCITT-FALSE)\n");
        tf_puts(1, "rom id   FBB3=");
        tf_hex8u(1, id);
        tf_puts(1, " FBC0=");
        tf_hex8u(1, revision);
        tf_puts(1, " FBBF=");
        tf_hex8u(1, model);
        tf_nl(1);
    }
    {
        struct maux_kstat_sys ks;
        if (maux_kstat_sys(&ks) == 0) {
            tf_puts(1, "banks    ");
            tf_u32(1, (unsigned)ks.banks_total);
            tf_puts(1, " total, ");
            tf_u32(1, (unsigned)ks.banks_free);
            tf_puts(1, " free, ");
            tf_u32(1, (unsigned)ks.banks_lazy);
            tf_puts(1, " lazy (SYS_KSTAT)\n");
            /* A2-4046: read-only aux summary from the same SYS_KSTAT
             * snapshot only -- banks_total is the kernel's probed
             * distinct aux bank count (incl. bank 0), each bank 64 KiB
             * physical (free.c). It is NOT a physical card capacity:
             * on a 64-bank RamWorks SYS_KSTAT reports 63 (a2945), so
             * never add a reserved-bank constant. $C073 untouched. */
            tf_puts(1, "aux      ");
            tf_u32(1, (unsigned)ks.banks_total * 64u);
            tf_puts(1, " KiB (");
            tf_u32(1, (unsigned)ks.banks_total);
            tf_puts(1, ks.banks_total == 1 ? " bank, SYS_KSTAT)\n"
                                            : " banks, SYS_KSTAT)\n");
        } else {
            tf_puts(1, "banks    unknown (SYS_KSTAT unavailable)\n");
            tf_puts(1, "aux      unknown (SYS_KSTAT unavailable)\n");
        }
    }
    if (verbose) {
        unsigned char sw[15];
        volatile unsigned char *page = LSS_PTR(0xC000u);
        for (i = 0; i < 15; i++)
            sw[i] = page[0x11 + i];     /* pure reads, $C011-$C01F */
        sw_summary(sw);
    }

    for (slot = 1; slot <= 7; ++slot) {
        volatile unsigned char *p = LSS_PTR(0xC000u + (slot << 8));
        volatile unsigned char *io = LSS_PTR(0xC080u + (slot << 4));
        unsigned char b01 = 0, b03 = 0, b05 = 0, b07 = 0, b0b = 0, b0c = 0;
        unsigned char cogs_id = 0, cogs_ver = 0, cogs_sta = 0, wpu_caps = 0;
        unsigned type = LSS_NONE, rtr = 0, rcr = 0, wpu = LSS_WPU_NONE;
        int internal = 0, softsp = 0, a2pico2 = 0, ramfactor = 0, cogs = 0, w5100 = 0, via = 0;
        int cogs_guard = 0;

        if (slot == 3 && (C017 & 0x80) == 0) {
            internal = 1;               /* $C3xx is the //e's 80-column ROM: not the card's */
        } else {
            b05 = slot_rd(p, 5);        /* pure reads: no store cycles */
            b07 = slot_rd(p, 7);
            b0b = slot_rd(p, 0x0B);
            b0c = slot_rd(p, 0x0C);
            type = lss_classify(0, 0, b05, b07, b0b, b0c);
            if (type == LSS_NONE && b05 == 0x03 && (b07 == 0x00 || b07 == 0x03 || b07 == 0x3C)) {
                b03 = slot_rd(p, 3);
                b01 = slot_rd(p, 1);    /* only inside the matched pattern */
                type = lss_classify(b01, b03, b05, b07, b0b, b0c);
            }
            if (type == LSS_SMARTPORT) {
                softsp = lss_softsp(p);
                if (!softsp)
                    ramfactor = lss_ramfactor(p);   /* A2-4041: ROM reads only */
            }
        }
        /* A2-1477 (A2-1373): a CoGS answers with ID $A2 in slot 3 (its registers are
         * not hidden by the 80-column ROM) and in a SmartPort slot whose ROM is not
         * the softSP. The probe reads +1/+5/+6 only, never DATA. */
        if (!ramfactor && (internal || (type == LSS_SMARTPORT && !softsp)))
            cogs = cogs_present(slot, &cogs_id, &cogs_ver, &cogs_sta);
        if (type == LSS_SMARTPORT && !softsp && !ramfactor && !cogs)
            a2pico2 = lss_a2pico2(p);
        /* A2-3775: a ROM-less slot (or slot 3 under the 80-column ROM) may be a
         * WPU. Read +5 first: on a CoGS that is ID $A2, while +0 is its DATA
         * FIFO. Anything claiming $A2 is left completely alone: no +0 WPU read
         * and no W5100 writes to +4..+6. Otherwise lss_wpu_probe reads only
         * +0..+3 and never writes. */
        if (type == LSS_NONE && !cogs) {
            /* Reuse the internal-ROM slot's A2CoGS sample: a fresh +5 read on
             * slot 3 would add one W5100 read to check-direct-slot5's count. */
            unsigned char id5 = internal ? cogs_id : cogs_rd(slot, SLOT_SIG_COGS_OFF_ID);

            if (id5 == SLOT_SIG_COGS_ID)
                cogs_guard = 1;
            else
                wpu = lss_wpu_probe(io, slot, &wpu_caps);
        }
        if (type == LSS_NONE && !cogs && !wpu && !cogs_guard)
            w5100 = lss_w5100(io, &rtr, &rcr);  /* a card with no ROM we know: look at its registers */
        if (!wpu && !cogs_guard && lss_wants_via(type, w5100, internal))
            via = lss_via(p);           /* A2-1250: a 6522 (Mockingboard) has no ROM either */
        tf_puts(1, "slot ");
        tf_u32(1, slot);
        tf_puts(1, "   ");
        if (internal) {
            tf_puts(1, "internal 80-column ROM (not scanned)");
            if (cogs)
                tf_puts(1, " + A2CoGS");
            if (wpu) {
                tf_puts(1, " + ");
                tf_puts(1, lss_wpu_name(wpu));
            }
            if (w5100)
                tf_puts(1, " + Uthernet II (W5100)");
        } else {
            if (cogs)
                tf_puts(1, "A2CoGS");
            else if (wpu)
                tf_puts(1, lss_wpu_name(wpu));
            else if (w5100)
                tf_puts(1, "Uthernet II (W5100)");
            else if (via)
                tf_puts(1, "Mockingboard");
            else if (ramfactor == LSS_RAMFACTOR_AE)
                tf_puts(1, "RamFactor (AE 1.04)");
            else if (ramfactor == LSS_RAMFACTOR_SLINKY)
                tf_puts(1, "RamFactor (Slinky)");
            else
                tf_puts(1, lss_name(type));
            if (softsp)
                tf_puts(1, " (A2Pico softSP)");
            else if (a2pico2)
                tf_puts(1, " (A2Pico2)");
        }
        tf_nl(1);
        if (verbose && type != LSS_NONE) {
            /* The slot's own $Cn00-$CnFF page. These are reads of the card's
             * ROM (or, for a Disk II, its registers); $CFFF at the end of the
             * scan deselects whatever this mapped. */
            tf_puts(1, "rom      ");
            hex16(1, 0xC000u + (slot << 8));            /* C500, not C0500: the
                                                         * slot's own page */
            tf_putc(1, '-');
            hex16(1, 0xC000u + (slot << 8) + 0xFFu);    /* C5FF */
            tf_puts(1, " crc ");
            hex16(1, lss_crc16(p, 256));
            tf_nl(1);
        }
        if (verbose && type == LSS_SMARTPORT) {
            /* A device count means a ProDOS MLI STATUS call, which can
             * disturb the card mid-transfer; the signature is free. */
            tf_puts(1, "smartport slot ");
            tf_u32(1, slot);
            tf_puts(1, "  signature ");
            tf_hex8u(1, b05); tf_putc(1, ' ');
            tf_hex8u(1, b07); tf_putc(1, ' ');
            tf_hex8u(1, b0b); tf_putc(1, ' ');
            tf_hex8u(1, b0c);
            tf_nl(1);
        }
        if (verbose && softsp) {
            unsigned entry = 0xC000u + (slot << 8) + slot_rd(p, 0xFF);

            tf_puts(1, "softsp   slot ");
            tf_u32(1, slot);
            tf_puts(1, "  block entry ");
            hex16(1, entry);
            tf_puts(1, ", SmartPort ");
            hex16(1, entry + 3);
            tf_nl(1);
        }
        if (verbose && cogs) {
            tf_puts(1, "cogs     slot ");
            tf_u32(1, slot);
            tf_puts(1, "  ID ");
            tf_hex8u(1, cogs_id);
            tf_puts(1, " VERSION ");
            tf_hex8u(1, cogs_ver);
            tf_puts(1, " STATUS ");
            tf_hex8u(1, cogs_sta);
            tf_puts(1, " (read-only)\n");
        }
        if (verbose && a2pico2) {
            tf_puts(1, "a2pico2  slot ");
            tf_u32(1, slot);
            tf_puts(1, "  A2Pico2 SmartPort ROM (crc B67E / tag)\n");
        }
        if (verbose && ramfactor) {
            tf_puts(1, "ramfactor slot ");
            tf_u32(1, slot);
            tf_puts(1, ramfactor == LSS_RAMFACTOR_AE
                          ? "  RamFactor (AE 1.04) sig FA "
                          : "  RamFactor (Slinky) sig FA ");
            tf_hex8u(1, slot_rd(p, 0xFA));
            tf_puts(1, " FB ");
            tf_hex8u(1, slot_rd(p, 0xFB));
            tf_puts(1, " FE ");
            tf_hex8u(1, slot_rd(p, 0xFE));
            tf_puts(1, " FF ");
            tf_hex8u(1, slot_rd(p, 0xFF));
            tf_puts(1, " (read-only)\n");
        }
        if (verbose && wpu) {
            char caps_text[64];

            tf_puts(1, "wpu      slot ");
            tf_u32(1, slot);
            tf_puts(1, "  ");
            tf_puts(1, lss_wpu_profile(wpu));
            if (wpu == LSS_WPU_SLOT1_FAST) {
                tf_puts(1, "  CAPS ");
                tf_hex8u(1, wpu_caps);
                tf_putc(1, ' ');
                lss_wpu_caps_text(wpu_caps, caps_text, sizeof caps_text);
                tf_puts(1, caps_text);
            } else if (wpu == LSS_WPU_FRAMED_V1) {
                tf_puts(1, "  ABI 0001");
            }
            tf_nl(1);
        }
        if (verbose && w5100) {
            tf_puts(1, "w5100    slot ");
            tf_u32(1, slot);
            tf_puts(1, "  registers ");
            hex16(1, 0xC084u + (slot << 4));
            tf_puts(1, "-");
            hex16(1, 0xC087u + (slot << 4));
            tf_puts(1, "  RTR=");
            hex16(1, rtr);
            tf_puts(1, " RCR=");
            tf_hex8u(1, (unsigned char)rcr);
            tf_nl(1);
        }
        if (verbose && via) {
            /* A2-1250: the two halves of the signature, named. The address
             * is the card's own T1L-L, the register TIMER_PRB_MB echoes. */
            tf_puts(1, "via      slot ");
            tf_u32(1, slot);
            tf_puts(1, "  6522 T1L-L ");
            hex16(1, 0xC006u + (slot << 8));
            tf_puts(1, " echo A5/5A, IER bit 7\n");
        }
    }
    if (verbose) {
        unsigned char reg[8];

        if (nsc_read_clock(reg)) {
            unsigned yy = slot_sig_bcd(reg[7]);
            unsigned hh = slot_sig_bcd((uint8_t)(reg[3] & 0x1Fu));

            if (reg[3] & 0x80u)
                hh = hh % 12u + ((reg[3] & 0x20u) ? 12u : 0u);
            tf_puts(1, "nsc      No-Slot Clock (DS1216E) ");
            tf_puts(1, yy >= 70u ? "19" : "20");
            dec2(1, yy);
            tf_putc(1, '-');
            dec2(1, slot_sig_bcd(reg[6]));
            tf_putc(1, '-');
            dec2(1, slot_sig_bcd(reg[5]));
            tf_putc(1, ' ');
            dec2(1, hh);
            tf_putc(1, ':');
            dec2(1, slot_sig_bcd(reg[2]));
            tf_putc(1, ':');
            dec2(1, slot_sig_bcd(reg[1]));
            tf_nl(1);
        }
    }
    (void)CLRROM;                       /* any $CFFF access (even a read)
                                         * deselects a selected $C800 ROM */
    (void)tf_flush();                   /* nothing pending after a '\n', but never leave a tail */
    return 0;
}

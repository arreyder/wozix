/* Accurate HOST model of the a2e0 Slot-7 A2Heaven RamFactor 8M (GH #78).
 * Sparse 4 KiB page-backed 8 MiB SRAM, 24-bit ADDRL/ADDRM/ADDRH registers,
 * exact DATA auto-increment across every power-of-two boundary, and bit-23
 * SRAM decode aliasing ($800000 -> $000000). */
#ifndef _RF8M_MOCK_H
#define _RF8M_MOCK_H

#include <stdint.h>
#include <stddef.h>

#define RF8M_MOCK_PAGE_SIZE 4096u
#define RF8M_MOCK_PAGES     (0x800000u / RF8M_MOCK_PAGE_SIZE)
#define RF8M_MOCK_MEM_SIZE  0x800000u

typedef enum {
    RF8M_ROM_DIP1_ON_BYTES = 0,  /* synthetic ON contract bytes ($F8=$00,$FF=$4E), CRC 853F */
    RF8M_ROM_DIP1_ON_CRC,        /* synthetic CRC 853F, signature disturbed */
    RF8M_ROM_DIP1_OFF_BYTES,     /* synthetic OFF contract bytes ($F8=$6F,$FF=$DB), CRC 945A */
    RF8M_ROM_DIP1_OFF_CRC,       /* synthetic CRC 945A, signature disturbed */
    RF8M_ROM_SOFTSP,             /* valid header + CRC 853F, overlapping "SoftSoftSP" at $20 */
    RF8M_ROM_A2PICO2,            /* valid header + CRC 853F, "A2Pico" at $30 */
    RF8M_ROM_A2PICO2_CRC,        /* valid header, CRC 0xB67E, no ASCII tag */
    RF8M_ROM_BAD_HEADER,         /* $01/$03/$05/$07 SmartPort header wrong */
    RF8M_ROM_UNKNOWN_ID          /* valid header but unknown ROM ID/CRC */
} rf8m_rom_kind;

/* Host-model SRAM media layouts in the RamFactor first 1 KiB (blocks 0..1).
 * RPM partition metadata and ProDOS-style volume data live in SRAM, never in
 * the slot ROM (A2-4048 red-team finding). */
typedef enum {
    RF8M_MEDIA_RAW_ZERO = 0,     /* erased all-zero disposable SRAM */
    RF8M_MEDIA_RAW_FF,           /* erased all-0xFF disposable SRAM */
    RF8M_MEDIA_PRODOS,           /* host-model non-zero ProDOS-like metadata */
    RF8M_MEDIA_RPM               /* host-model non-zero RPM partition metadata */
} rf8m_media_layout;

typedef struct rf8m_mock {
    uint8_t present;
    uint8_t slot;
    uint8_t addr_l, addr_m, addr_h;   /* full 24-bit pointer (ADDRH all 8 bits) */
    uint8_t rom[256];
    uint8_t *pages[RF8M_MOCK_PAGES];

    /* Observable invariant counters. */
    uint32_t data_reads, data_writes;
    uint32_t reg_reads, reg_writes;
    uint32_t other_io_touches;        /* accesses outside this card's 4 regs */
    uint32_t alias_accesses;          /* data accesses with address >= $800000 */
    uint32_t alias_wraps;             /* $7FFFFF -> $800000 increments */
    uint32_t ptr24_wraps;             /* $FFFFFF -> $000000 increments */
    uint32_t max_addr_seen;
    uint32_t ro_violations;           /* writes while writable_enabled == 0 */
    uint32_t out_of_extent_writes;    /* writes outside disposable extent */

    /* Explicit writable disposable extent (driver writes only when open). */
    int writable_enabled;
    uint32_t writable_start_block;
    uint32_t writable_blocks;

    /* IRQ/preemption model: clobber ADDRL/ADDRM/ADDRH only outside a
     * critical section (simulating SEI around each driver chunk). */
    int crit_depth;
    uint32_t crit_entries, crit_exits;
    uint32_t disturb_after;           /* 0 disables automatic disturbance */
    uint32_t next_disturb;
    uint32_t irq_injections;
    int irq_pending;
    uint8_t disturb_l, disturb_m, disturb_h;
} rf8m_mock;

void rf8m_mock_init(rf8m_mock *m, uint8_t slot);
void rf8m_mock_free(rf8m_mock *m);

/* Synthetic ROM construction: CRC-16/CCITT-FALSE solved to the hardware ID
 * value using only observed header/signature/CRC contract bytes; no verbatim
 * slot-ROM data is embedded. */
void rf8m_mock_build_rom(rf8m_mock *m, rf8m_rom_kind kind);
void rf8m_mock_set_present(rf8m_mock *m, int present);
void rf8m_mock_set_media_layout(rf8m_mock *m, rf8m_media_layout layout);

/* Absolute-address slot I/O ($C080 + slot*16 + reg), as on the //e bus. */
uint8_t rf8m_mock_io_read(rf8m_mock *m, uint16_t addr);
void rf8m_mock_io_write(rf8m_mock *m, uint16_t addr, uint8_t val);
uint8_t rf8m_mock_rom_read(rf8m_mock *m, uint8_t offset);

/* Direct register helpers (reg 0..3) used by the bus-injected driver. */
uint8_t rf8m_mock_reg_read(rf8m_mock *m, uint8_t reg);
void rf8m_mock_reg_write(rf8m_mock *m, uint8_t reg, uint8_t val);

/* Sparse physical memory helpers (23-bit decode, bit 23 ignored). */
uint8_t rf8m_mock_peek(const rf8m_mock *m, uint32_t addr);
void rf8m_mock_poke(rf8m_mock *m, uint32_t addr, uint8_t val);
void rf8m_mock_fill_block(rf8m_mock *m, uint32_t block, uint8_t seed);

/* IRQ/preemption hooks. */
void rf8m_mock_clobber_addr(rf8m_mock *m, uint8_t l, uint8_t mm, uint8_t h);
void rf8m_mock_inject_irq(rf8m_mock *m);
void rf8m_mock_maybe_disturb(rf8m_mock *m);

uint16_t rf8m_crc16_ccitt(const uint8_t *p, size_t n);

#endif /* _RF8M_MOCK_H */

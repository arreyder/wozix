/* Accurate HOST model of the A2Heaven RamFactor 8M card (GH #78). */
#include "rf8m_mock.h"

#include <stdlib.h>
#include <string.h>

uint16_t rf8m_crc16_ccitt(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xFFFFu;
    size_t i;
    unsigned b;

    for (i = 0; i < n; ++i) {
        crc ^= (uint16_t)p[i] << 8;
        for (b = 0; b < 8; ++b) {
            if (crc & 0x8000u)
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            else
                crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

void rf8m_mock_init(rf8m_mock *m, uint8_t slot)
{
    memset(m, 0, sizeof(*m));
    m->slot = slot;
    m->present = 1u;
    m->disturb_l = 0xAAu;
    m->disturb_m = 0x55u;
    m->disturb_h = 0x01u;
    rf8m_mock_build_rom(m, RF8M_ROM_DIP1_ON_BYTES);
}

void rf8m_mock_free(rf8m_mock *m)
{
    unsigned i;

    if (!m)
        return;
    for (i = 0; i < RF8M_MOCK_PAGES; ++i) {
        free(m->pages[i]);
        m->pages[i] = NULL;
    }
}

void rf8m_mock_set_present(rf8m_mock *m, int present)
{
    m->present = present ? 1u : 0u;
}

uint8_t rf8m_mock_peek(const rf8m_mock *m, uint32_t addr)
{
    uint32_t phys = addr & (RF8M_MOCK_MEM_SIZE - 1u);
    uint32_t page = phys >> 12;
    const uint8_t *p = m->pages[page];

    if (!p)
        return 0;
    return p[phys & (RF8M_MOCK_PAGE_SIZE - 1u)];
}

void rf8m_mock_poke(rf8m_mock *m, uint32_t addr, uint8_t val)
{
    uint32_t phys = addr & (RF8M_MOCK_MEM_SIZE - 1u);
    uint32_t page = phys >> 12;
    uint8_t *p = m->pages[page];

    if (!p) {
        p = (uint8_t *)calloc(1u, RF8M_MOCK_PAGE_SIZE);
        if (!p)
            abort();
        m->pages[page] = p;
    }
    p[phys & (RF8M_MOCK_PAGE_SIZE - 1u)] = val;
}

void rf8m_mock_fill_block(rf8m_mock *m, uint32_t block, uint8_t seed)
{
    uint32_t base = (block * 512u) & (RF8M_MOCK_MEM_SIZE - 1u);
    unsigned i;

    for (i = 0; i < 512u; ++i)
        rf8m_mock_poke(m, base + i, (uint8_t)(seed + i * 31u));
}

static uint8_t data_access(rf8m_mock *m, int is_write, uint8_t val)
{
    uint32_t ptr = ((uint32_t)m->addr_h << 16) |
                   ((uint32_t)m->addr_m << 8) | m->addr_l;
    uint32_t phys = ptr & (RF8M_MOCK_MEM_SIZE - 1u);
    uint8_t out;

    if (ptr > m->max_addr_seen)
        m->max_addr_seen = ptr;
    if (ptr & 0x800000u)
        m->alias_accesses++;

    if (is_write) {
        uint32_t block = phys / 512u;
        m->data_writes++;
        if (!m->writable_enabled) {
            m->ro_violations++;
        } else if (block < m->writable_start_block ||
                   block >= m->writable_start_block + m->writable_blocks) {
            m->out_of_extent_writes++;
        } else {
            rf8m_mock_poke(m, phys, val);
        }
        out = val;
    } else {
        m->data_reads++;
        out = rf8m_mock_peek(m, phys);
    }

    ptr = (ptr + 1u) & 0xFFFFFFu;
    if (ptr == 0u)
        m->ptr24_wraps++;
    if (ptr == 0x800000u)
        m->alias_wraps++;
    m->addr_l = (uint8_t)(ptr & 0xFFu);
    m->addr_m = (uint8_t)((ptr >> 8) & 0xFFu);
    m->addr_h = (uint8_t)((ptr >> 16) & 0xFFu);
    return out;
}

uint8_t rf8m_mock_reg_read(rf8m_mock *m, uint8_t reg)
{
    if (reg > 3u)
        return 0xFFu;
    if (!m->present)
        return 0xFFu;
    if (reg == 3u)
        return data_access(m, 0, 0);
    m->reg_reads++;
    switch (reg) {
    case 0: return m->addr_l;
    case 1: return m->addr_m;
    default: return m->addr_h;
    }
}

void rf8m_mock_reg_write(rf8m_mock *m, uint8_t reg, uint8_t val)
{
    if (reg > 3u) {
        m->other_io_touches++;
        return;
    }
    if (!m->present) {
        m->other_io_touches++;
        return;
    }
    if (reg == 3u) {
        (void)data_access(m, 1, val);
        return;
    }
    m->reg_writes++;
    switch (reg) {
    case 0: m->addr_l = val; break;
    case 1: m->addr_m = val; break;
    default: m->addr_h = val; break;
    }
}

uint8_t rf8m_mock_io_read(rf8m_mock *m, uint16_t addr)
{
    uint16_t base = (uint16_t)(0xC080u + (uint16_t)m->slot * 16u);

    if (!m->present)
        return 0xFFu;
    if (addr < base || addr >= (uint16_t)(base + 4u)) {
        m->other_io_touches++;
        return 0xFFu;
    }
    return rf8m_mock_reg_read(m, (uint8_t)(addr - base));
}

void rf8m_mock_io_write(rf8m_mock *m, uint16_t addr, uint8_t val)
{
    uint16_t base = (uint16_t)(0xC080u + (uint16_t)m->slot * 16u);

    if (addr < base || addr >= (uint16_t)(base + 4u)) {
        m->other_io_touches++;
        return;
    }
    if (!m->present)
        return;
    rf8m_mock_reg_write(m, (uint8_t)(addr - base), val);
}

uint8_t rf8m_mock_rom_read(rf8m_mock *m, uint8_t offset)
{
    if (!m->present)
        return 0xFFu;
    return m->rom[offset];
}

void rf8m_mock_clobber_addr(rf8m_mock *m, uint8_t l, uint8_t mm, uint8_t h)
{
    if (m->crit_depth > 0) {
        m->irq_pending = 1;
        return;
    }
    m->addr_l = l;
    m->addr_m = mm;
    m->addr_h = h;
    m->irq_injections++;
}

void rf8m_mock_maybe_disturb(rf8m_mock *m)
{
    uint32_t total;

    if (!m->irq_pending && !m->disturb_after)
        return;
    total = m->data_reads + m->data_writes;
    if (!m->irq_pending && total < m->next_disturb)
        return;
    if (m->crit_depth > 0) {
        m->irq_pending = 1;
        return;
    }
    m->addr_l = m->disturb_l;
    m->addr_m = m->disturb_m;
    m->addr_h = m->disturb_h;
    m->irq_pending = 0;
    m->irq_injections++;
    if (m->disturb_after) {
        while (m->next_disturb <= total)
            m->next_disturb += m->disturb_after;
    }
}

void rf8m_mock_inject_irq(rf8m_mock *m)
{
    m->irq_pending = 1;
    rf8m_mock_maybe_disturb(m);
    if (m->irq_pending && m->crit_depth == 0) {
        m->addr_l = m->disturb_l;
        m->addr_m = m->disturb_m;
        m->addr_h = m->disturb_h;
        m->irq_pending = 0;
        m->irq_injections++;
    }
}

void rf8m_mock_set_media_layout(rf8m_mock *m, rf8m_media_layout layout)
{
    unsigned i;

    for (i = 0; i < 1024u; ++i)
        rf8m_mock_poke(m, i, 0x00u);
    switch (layout) {
    case RF8M_MEDIA_RAW_FF:
        for (i = 0; i < 1024u; ++i)
            rf8m_mock_poke(m, i, 0xFFu);
        break;
    case RF8M_MEDIA_PRODOS:
        rf8m_mock_poke(m, 0, 'P');
        rf8m_mock_poke(m, 1, 'R');
        rf8m_mock_poke(m, 2, 'O');
        rf8m_mock_poke(m, 3, 'D');
        rf8m_mock_poke(m, 4, 'O');
        rf8m_mock_poke(m, 5, 'S');
        rf8m_mock_poke(m, 0x10u, 0xF0u);
        rf8m_mock_poke(m, 0x11u, 0x03u);
        break;
    case RF8M_MEDIA_RPM:
        rf8m_mock_poke(m, 0, 'R');
        rf8m_mock_poke(m, 1, 'P');
        rf8m_mock_poke(m, 2, 'M');
        rf8m_mock_poke(m, 512u, 0x52u);
        rf8m_mock_poke(m, 513u, 0x50u);
        rf8m_mock_poke(m, 514u, 0x4Du);
        break;
    case RF8M_MEDIA_RAW_ZERO:
    default:
        break;
    }
}

static void put_str(uint8_t *rom, unsigned off, const char *s)
{
    while (*s && off < 256u)
        rom[off++] = (uint8_t)*s++;
}

void rf8m_mock_build_rom(rf8m_mock *m, rf8m_rom_kind kind)
{
    uint8_t *rom = m->rom;
    uint32_t want_crc;
    unsigned i, b1, b2;
    int found = 0;
    uint8_t saved_d0, saved_d1;

    memset(rom, 0, 256u);
    rom[0x00] = 0x01u;
    rom[0x01] = 0x20u;
    rom[0x03] = 0x00u;
    rom[0x05] = 0x03u;
    rom[0x07] = 0x00u;
    put_str(rom, 0xE0u, "RAMFACTOR-8M");

    switch (kind) {
    case RF8M_ROM_DIP1_ON_BYTES:
        rom[0xF8] = 0x00u;
        rom[0xFA] = 0x11u; rom[0xFB] = 0x01u;
        rom[0xFE] = 0x4Fu; rom[0xFF] = 0x4Eu;
        want_crc = 0x853Fu;
        break;
    case RF8M_ROM_DIP1_ON_CRC:
        rom[0xFA] = 0x3Cu; rom[0xFB] = 0x5Au;
        rom[0xFE] = 0xA5u; rom[0xFF] = 0xC3u;
        want_crc = 0x853Fu;
        break;
    case RF8M_ROM_DIP1_OFF_BYTES:
        rom[0xF8] = 0x6Fu;
        rom[0xFA] = 0xAEu; rom[0xFB] = 0x01u;
        rom[0xFE] = 0x4Fu; rom[0xFF] = 0xDBu;
        want_crc = 0x945Au;
        break;
    case RF8M_ROM_DIP1_OFF_CRC:
        rom[0xFA] = 0x3Cu; rom[0xFB] = 0x5Au;
        rom[0xFE] = 0xA5u; rom[0xFF] = 0xC3u;
        want_crc = 0x945Au;
        break;
    case RF8M_ROM_SOFTSP:
        put_str(rom, 0x20u, "SoftSoftSP");  /* overlapping fallback marker */
        rom[0xFA] = 0x11u; rom[0xFB] = 0x01u;
        rom[0xFE] = 0x4Fu; rom[0xFF] = 0x4Eu;
        want_crc = 0x853Fu;
        break;
    case RF8M_ROM_A2PICO2:
        put_str(rom, 0x30u, "A2Pico2");    /* marker away from tail */
        rom[0xFA] = 0x11u; rom[0xFB] = 0x01u;
        rom[0xFE] = 0x4Fu; rom[0xFF] = 0x4Eu;
        want_crc = 0x853Fu;
        break;
    case RF8M_ROM_A2PICO2_CRC:
        /* Valid SmartPort ON-like header/signatures, CRC $B67E, no tag. */
        rom[0xFA] = 0x11u; rom[0xFB] = 0x01u;
        rom[0xFE] = 0x4Fu; rom[0xFF] = 0x4Eu;
        want_crc = 0xB67Eu;
        break;
    case RF8M_ROM_BAD_HEADER:
        rom[0x01] = 0x00u;
        want_crc = 0x853Fu;
        break;
    case RF8M_ROM_UNKNOWN_ID:
    default:
        rom[0xFA] = 0x00u; rom[0xFB] = 0x00u;
        rom[0xFE] = 0x00u; rom[0xFF] = 0x00u;
        want_crc = 0x1234u;
        break;
    }

    /* Solve two free padding bytes ($D0-$D1) for the target CRC.
     * Reverse the fixed tail $D2-$FF from want_crc, then brute-force the
     * 16-bit pad pair against that 16-bit target state (~131k byte steps). */
    saved_d0 = rom[0xD0];
    saved_d1 = rom[0xD1];
    {
        uint16_t tail_state = (uint16_t)want_crc;
        uint16_t prefix_state = 0xFFFFu;
        int k;
        for (k = 255; k >= 0xD2; --k) {
            int bit;
            for (bit = 0; bit < 8; ++bit) {
                uint16_t old15 = (uint16_t)(tail_state & 1u);
                uint16_t v = (uint16_t)(tail_state ^ (old15 ? 0x1021u : 0u));
                tail_state = (uint16_t)((v >> 1) | (old15 ? 0x8000u : 0u));
            }
            tail_state ^= (uint16_t)rom[k] << 8;
        }
        /* Prefix fold using the same byte step. */
        prefix_state = 0xFFFFu;
        for (k = 0; k < 0xD0; ++k) {
            uint16_t c = prefix_state ^ ((uint16_t)rom[k] << 8);
            int j;
            for (j = 0; j < 8; ++j)
                c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ 0x1021u)
                                  : (uint16_t)(c << 1);
            prefix_state = c;
        }
        for (b1 = 0; b1 < 256u && !found; ++b1) {
            uint16_t c1 = prefix_state ^ ((uint16_t)b1 << 8);
            int j;
            for (j = 0; j < 8; ++j)
                c1 = (c1 & 0x8000u) ? (uint16_t)((c1 << 1) ^ 0x1021u)
                                    : (uint16_t)(c1 << 1);
            for (b2 = 0; b2 < 256u; ++b2) {
                uint16_t c2 = c1 ^ ((uint16_t)b2 << 8);
                for (j = 0; j < 8; ++j)
                    c2 = (c2 & 0x8000u) ? (uint16_t)((c2 << 1) ^ 0x1021u)
                                        : (uint16_t)(c2 << 1);
                if (c2 == tail_state) {
                    rom[0xD0] = (uint8_t)b1;
                    rom[0xD1] = (uint8_t)b2;
                    found = 1;
                    break;
                }
            }
        }
    }
    if (!found) {
        rom[0xD0] = saved_d0;
        rom[0xD1] = saved_d1;
    }
    (void)i;
}

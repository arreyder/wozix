/* test_wpu_a2pico2_slot1_rom.c - gh#50 / A2-3798 host tests.
 *
 * Part 1 exercises the portable bounded Slot-1 executable ROM template
 * (validation, immutable snapshot publication pinned through RTS, nested
 * interrupt callers, reset, address visibility).
 *
 * Part 2 runs a W65C02 guest in vrEmu6502 with a //e-style memory model:
 * INTCXROM ($C006/$C007/$C015), slot IOSEL pages $C100-$C7FF, the
 * expansion-ROM latch selected by IOSEL reads and cleared by $CFFF, a
 * Slot-1 fast-plane ID/FIFO/result shadow, and the card's bounded
 * $C180-$C186 template.  It checks interrupts, mapping changes, absent-card
 * fallback, reset, and measures guest cycles for the template versus normal
 * FIFO/result reads and RAM code.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vrEmu6502.h"
#include "wpu_a2pico2_slot1_rom.h"

static int checks;
static int failures;

#define CHECK(cond)                                                       \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            failures++;                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,       \
                    #cond);                                               \
        }                                                                 \
    } while (0)

static int same_bytes(const uint8_t *a, const uint8_t *b, size_t n)
{
    size_t i;

    for (i = 0u; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static void fill_template(uint8_t out[WPU_S1ROM_TEMPLATE_LEN],
                          uint8_t a, uint8_t x, uint8_t y)
{
    out[0] = 0xA9u;
    out[1] = a;
    out[2] = 0xA2u;
    out[3] = x;
    out[4] = 0xA0u;
    out[5] = y;
    out[6] = 0x60u;
}

/* ---------------------------------------------------------------- part 1 */

static void test_validation_and_baseline(void)
{
    wpu_a2pico2_slot1_rom_t r;
    uint8_t t[WPU_S1ROM_TEMPLATE_LEN];
    uint8_t active[WPU_S1ROM_TEMPLATE_LEN];
    uint8_t bad[WPU_S1ROM_TEMPLATE_LEN];
    unsigned i;

    fill_template(t, 0xDEu, 0xADu, 0xBEu);
    CHECK(wpu_a2pico2_slot1_rom_validate_template(t, sizeof(t)) == 1);
    CHECK(wpu_a2pico2_slot1_rom_validate_template(NULL, sizeof(t)) == 0);
    CHECK(wpu_a2pico2_slot1_rom_validate_template(t, sizeof(t) - 1u) == 0);
    CHECK(wpu_a2pico2_slot1_rom_validate_template(t, sizeof(t) + 1u) == 0);

    /* Only the exact LDA/LDX/LDY immediate + RTS opcode shape is legal.
     * Immediate bytes are data; anything else is arbitrary payload. */
    memcpy(bad, t, sizeof(bad));
    bad[0] = 0xEAu;
    CHECK(wpu_a2pico2_slot1_rom_validate_template(bad, sizeof(bad)) == 0);
    memcpy(bad, t, sizeof(bad));
    bad[2] = 0x00u;
    CHECK(wpu_a2pico2_slot1_rom_validate_template(bad, sizeof(bad)) == 0);
    memcpy(bad, t, sizeof(bad));
    bad[4] = 0x8Du;
    CHECK(wpu_a2pico2_slot1_rom_validate_template(bad, sizeof(bad)) == 0);
    memcpy(bad, t, sizeof(bad));
    bad[6] = 0xEAu;
    CHECK(wpu_a2pico2_slot1_rom_validate_template(bad, sizeof(bad)) == 0);

    wpu_a2pico2_slot1_rom_init(&r);
    CHECK(r.active_generation == 1u);
    CHECK(r.pinned == 0u);
    CHECK(r.pending_valid == 0u);
    CHECK(wpu_a2pico2_slot1_rom_pinned(&r) == 0);
    wpu_a2pico2_slot1_rom_get_active(&r, active);
    {
        uint8_t fixed[WPU_S1ROM_TEMPLATE_LEN];

        fill_template(fixed, WPU_S1ROM_FIXED_A, WPU_S1ROM_FIXED_X,
                      WPU_S1ROM_FIXED_Y);
        CHECK(same_bytes(active, fixed, sizeof(fixed)) == 1);
    }

    CHECK(wpu_a2pico2_slot1_rom_is_exec_addr(0x017Fu) == 0);
    CHECK(wpu_a2pico2_slot1_rom_is_exec_addr(0x0180u) == 1);
    CHECK(wpu_a2pico2_slot1_rom_is_exec_addr(0x0186u) == 1);
    CHECK(wpu_a2pico2_slot1_rom_is_exec_addr(0x0187u) == 0);
    CHECK(wpu_a2pico2_slot1_rom_is_exec_addr(0x0100u) == 0);
    CHECK(wpu_a2pico2_slot1_rom_is_exec_addr(0x0800u) == 0);
    CHECK(wpu_a2pico2_slot1_rom_is_exec_addr(0x0090u) == 0);

    CHECK(wpu_a2pico2_slot1_rom_should_drive_at(&r, 0x0180u, 1) == 1);
    CHECK(wpu_a2pico2_slot1_rom_should_drive_at(&r, 0x0186u, 1) == 1);
    CHECK(wpu_a2pico2_slot1_rom_should_drive_at(&r, 0x0180u, 0) == 0);
    CHECK(wpu_a2pico2_slot1_rom_should_drive_at(&r, 0x0187u, 1) == 0);
    CHECK(wpu_a2pico2_slot1_rom_should_drive_at(&r, 0x0100u, 1) == 0);
    CHECK(wpu_a2pico2_slot1_rom_should_drive_at(&r, 0x0800u, 1) == 0);
    CHECK(wpu_a2pico2_slot1_rom_should_drive_at(NULL, 0x0180u, 1) == 0);

    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x017Fu) == 0xFFu);
    CHECK(r.reads == 0u);
    for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        CHECK(wpu_a2pico2_slot1_rom_read(&r, (uint16_t)(0x0180u + i)) ==
              active[i]);
    CHECK(r.enters == 1u);
    CHECK(r.returns == 1u);
    CHECK(r.pinned == 0u);
    CHECK(r.reads == WPU_S1ROM_TEMPLATE_LEN);
}

static void test_pin_publication_and_nested_callers(void)
{
    wpu_a2pico2_slot1_rom_t r;
    uint8_t a[WPU_S1ROM_TEMPLATE_LEN];
    uint8_t b[WPU_S1ROM_TEMPLATE_LEN];
    uint8_t c[WPU_S1ROM_TEMPLATE_LEN];
    uint8_t d[WPU_S1ROM_TEMPLATE_LEN];
    uint8_t active[WPU_S1ROM_TEMPLATE_LEN];
    unsigned i;

    fill_template(a, 0x11u, 0x22u, 0x33u);
    fill_template(b, 0x44u, 0x55u, 0x66u);
    fill_template(c, 0x77u, 0x88u, 0x99u);
    fill_template(d, 0xAAu, 0xBBu, 0xCCu);
    wpu_a2pico2_slot1_rom_init(&r);

    /* Unpinned publication swaps a complete snapshot immediately. */
    CHECK(wpu_a2pico2_slot1_rom_publish(&r, b, sizeof(b)) == 1);
    CHECK(r.active_generation == 2u);
    CHECK(r.publishes_committed == 1u);
    wpu_a2pico2_slot1_rom_get_active(&r, active);
    CHECK(same_bytes(active, b, sizeof(b)) == 1);

    /* Start a call (offset 0 pins), publish C while pinned, then finish
     * the call.  Every byte comes from B; C commits only after RTS. */
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == b[0]);
    CHECK(wpu_a2pico2_slot1_rom_pinned(&r) == 1);
    CHECK(wpu_a2pico2_slot1_rom_publish(&r, c, sizeof(c)) == 1);
    CHECK(r.pending_valid == 1u);
    CHECK(r.active_generation == 2u);
    CHECK(r.publishes_pending == 1u);
    for (i = 1u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        CHECK(wpu_a2pico2_slot1_rom_read(&r, (uint16_t)(0x0180u + i)) ==
              b[i]);
    CHECK(r.pinned == 0u);
    CHECK(r.pending_valid == 0u);
    CHECK(r.active_generation == 3u);
    CHECK(r.publishes_committed == 2u);
    wpu_a2pico2_slot1_rom_get_active(&r, active);
    CHECK(same_bytes(active, c, sizeof(c)) == 1);

    /* Invalid publication is rejected without touching the pending bank. */
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == c[0]);
    CHECK(wpu_a2pico2_slot1_rom_publish(&r, d, sizeof(d)) == 1);
    CHECK(r.pending_valid == 1u);
    {
        uint8_t bad[WPU_S1ROM_TEMPLATE_LEN];

        memcpy(bad, b, sizeof(bad));
        bad[0] = 0xEAu;
        CHECK(wpu_a2pico2_slot1_rom_publish(&r, bad, sizeof(bad)) == 0);
        CHECK(r.rejects == 1u);
        CHECK(r.pending_valid == 1u);
    }
    /* Newer valid publication while pinned replaces the pending bank. */
    CHECK(wpu_a2pico2_slot1_rom_publish(&r, b, sizeof(b)) == 1);
    CHECK(r.publishes_pending == 3u);
    /* Re-entrant entry reads (W65C02S IRQ-entry dummy reads of PC at
     * $C180, or a stray data read) are idempotent on the single-bit pin:
     * the flag stays set, no depth leaks, and the outer call's single
     * RTS commits the latest pending snapshot B exactly once.  (A true
     * nested template call mid-flight is excluded by the documented
     * SEI-across-JSR caller precondition; see test_pin_dummy_read_boundaries.) */
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == c[0]);
    CHECK(r.pinned == 1u);
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == c[0]);
    CHECK(r.pinned == 1u);
    for (i = 1u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        CHECK(wpu_a2pico2_slot1_rom_read(&r, (uint16_t)(0x0180u + i)) ==
              c[i]);
    CHECK(r.pinned == 0u);
    CHECK(r.pending_valid == 0u);
    CHECK(r.active_generation == 5u);
    wpu_a2pico2_slot1_rom_get_active(&r, active);
    CHECK(same_bytes(active, b, sizeof(b)) == 1);
    CHECK(r.enters == 4u);
    CHECK(r.returns == 2u);

    /* Reset drops pending/pin and restores the fixed baseline. */
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == b[0]);
    CHECK(wpu_a2pico2_slot1_rom_publish(&r, c, sizeof(c)) == 1);
    wpu_a2pico2_slot1_rom_reset(&r);
    CHECK(r.pinned == 0u);
    CHECK(r.pending_valid == 0u);
    CHECK(r.resets == 1u);
    wpu_a2pico2_slot1_rom_get_active(&r, active);
    CHECK(same_bytes(active, a, sizeof(a)) == 1); /* fixed baseline */
    for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        CHECK(wpu_a2pico2_slot1_rom_read(&r, (uint16_t)(0x0180u + i)) ==
              a[i]);
    CHECK(r.pinned == 0u);
}

/* Boundary dummy-read regressions (KERN-01): W65C02S IRQ/NMI entry
 * dummy-reads PC twice without incrementing it.  An IRQ at PC=$C180
 * must not leak pin state, and an IRQ at PC=$C186 must not double-commit. */
static void test_pin_dummy_read_boundaries(void)
{
    wpu_a2pico2_slot1_rom_t r;
    uint8_t b[WPU_S1ROM_TEMPLATE_LEN];
    uint8_t c[WPU_S1ROM_TEMPLATE_LEN];
    uint8_t active[WPU_S1ROM_TEMPLATE_LEN];
    unsigned i;

    fill_template(b, 0x44u, 0x55u, 0x66u);
    fill_template(c, 0x77u, 0x88u, 0x99u);
    wpu_a2pico2_slot1_rom_init(&r);
    CHECK(wpu_a2pico2_slot1_rom_publish(&r, b, sizeof(b)) == 1);
    CHECK(r.active_generation == 2u);

    /* PC=$C180 boundary: entry read + two IRQ-entry dummy reads of the
     * same address, then the real fetches.  Pin stays a clean flag and
     * the single RTS unpins (old counter leaked +2 and wedged forever). */
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == b[0]);
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == b[0]);
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == b[0]);
    CHECK(r.pinned == 1u);
    CHECK(wpu_a2pico2_slot1_rom_publish(&r, c, sizeof(c)) == 1);
    CHECK(r.pending_valid == 1u);
    for (i = 1u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        CHECK(wpu_a2pico2_slot1_rom_read(&r, (uint16_t)(0x0180u + i)) ==
              b[i]);
    CHECK(r.pinned == 0u);
    CHECK(r.pending_valid == 0u);
    CHECK(r.active_generation == 3u);
    CHECK(r.publishes_committed == 2u);
    wpu_a2pico2_slot1_rom_get_active(&r, active);
    CHECK(same_bytes(active, c, sizeof(c)) == 1);

    /* Stray data read of $C180 with no call: pins, then the next real
     * call's RTS self-heals and unpins (old counter wedged at >=1). */
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == c[0]);
    CHECK(r.pinned == 1u);
    for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        CHECK(wpu_a2pico2_slot1_rom_read(&r, (uint16_t)(0x0180u + i)) ==
              c[i]);
    CHECK(r.pinned == 0u);

    /* PC=$C186 boundary: real RTS fetch plus two IRQ-entry dummy reads
     * of $C186.  With a pending snapshot the first $C186 commits it
     * exactly once; dummy reads return the new bank's identical 0x60
     * and never re-commit or wedge (old counter dropped early/double). */
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0180u) == c[0]);
    CHECK(wpu_a2pico2_slot1_rom_publish(&r, b, sizeof(b)) == 1);
    CHECK(r.pending_valid == 1u);
    for (i = 1u; i < WPU_S1ROM_RTS_OFFSET; i++)
        CHECK(wpu_a2pico2_slot1_rom_read(&r, (uint16_t)(0x0180u + i)) ==
              c[i]);
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0186u) == 0x60u);
    CHECK(r.pinned == 0u);
    CHECK(r.pending_valid == 0u);
    CHECK(r.publishes_committed == 3u);
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0186u) == 0x60u);
    CHECK(wpu_a2pico2_slot1_rom_read(&r, 0x0186u) == 0x60u);
    CHECK(r.pinned == 0u);
    CHECK(r.publishes_committed == 3u);
    wpu_a2pico2_slot1_rom_get_active(&r, active);
    CHECK(same_bytes(active, b, sizeof(b)) == 1);
}

/* ---------------------------------------------------------------- part 2 */

typedef struct {
    uint8_t mem[65536];
    wpu_a2pico2_slot1_rom_t rom;
    VrEmu6502 *cpu;
    uint64_t cycles;
    uint64_t irq_at_cycle;
    uint16_t irq_clear_pc;
    uint16_t publish_at_addr;
    uint8_t publish_template[WPU_S1ROM_TEMPLATE_LEN];
    int publish_done;
    int irq_fired;
    int card_present;
    int intcxrom;
    int exp_latch;
    unsigned fifo_pos;
    uint8_t fifo[4];
    unsigned card_reads;
    unsigned card_writes;
    unsigned internal_reads;
    unsigned exp_reads;
} sim_t;

static sim_t *g_sim;

static uint8_t sim_read(uint16_t addr, bool isDbg)
{
    sim_t *s = g_sim;

    if (addr == 0xCFFF) {
        if (!isDbg)
            s->exp_latch = 0;
        return 0xFFu;
    }
    if (addr >= 0xC000u && addr < 0xC100u) {
        if (addr == 0xC015u)
            return s->intcxrom ? 0x80u : 0x00u;
        if (addr >= 0xC090u && addr <= 0xC09Fu) {
            if (!s->card_present)
                return 0xFFu;
            if (addr == 0xC090u)
                return 0x57u; /* ID0 'W' */
            if (addr == 0xC091u)
                return 0x50u; /* ID1 'P' */
            if (addr == 0xC096u) {
                unsigned p = s->fifo_pos < 4u ? s->fifo_pos : 3u;
                uint8_t b = s->fifo[p];

                if (!isDbg && s->fifo_pos < 4u)
                    s->fifo_pos++;
                return b;
            }
            if (addr >= 0xC09Au && addr <= 0xC09Du)
                return s->fifo[addr - 0xC09Au];
            return 0u;
        }
        return s->mem[addr];
    }
    if (addr >= 0xC100u && addr < 0xC800u) {
        unsigned slot = (unsigned)((addr >> 8) & 0x07u);

        if (s->intcxrom) {
            if (!isDbg)
                s->internal_reads++;
            return s->mem[addr];
        }
        if (!isDbg)
            s->exp_latch = (int)slot;
        if (slot == 1u) {
            if (s->card_present &&
                wpu_a2pico2_slot1_rom_should_drive_at(&s->rom, (uint16_t)(addr & 0x0FFFu), 1)) {
                if (!isDbg) {
                    s->card_reads++;
                    if (s->publish_at_addr == addr && !s->publish_done) {
                        s->publish_done = 1;
                        (void)wpu_a2pico2_slot1_rom_publish(
                            &s->rom, s->publish_template,
                            WPU_S1ROM_TEMPLATE_LEN);
                    }
                    return wpu_a2pico2_slot1_rom_read(&s->rom, (uint16_t)(addr & 0x0FFFu));
                }
            }
            return 0xFFu; /* absent card / undriven slot ROM page */
        }
        return slot == 7u ? 0xEAu : 0xFFu;
    }
    if (addr >= 0xC800u && addr < 0xD000u) {
        if (s->intcxrom) {
            if (!isDbg)
                s->internal_reads++;
            return s->mem[addr];
        }
        if (!isDbg)
            s->exp_reads++;
        /* The card has no $C800 expansion ROM and never drives IOSTROBE. */
        if (s->exp_latch == 7)
            return 0x77u;
        if (s->exp_latch == 1)
            return 0xFFu;
        return 0xFFu;
    }
    return s->mem[addr];
}

static void sim_write(uint16_t addr, uint8_t val)
{
    sim_t *s = g_sim;

    if (addr == 0xC006u) {
        s->intcxrom = 0;
        return;
    }
    if (addr == 0xC007u) {
        s->intcxrom = 1;
        return;
    }
    if (addr == 0xCFFF) {
        s->exp_latch = 0;
        return;
    }
    if (addr >= 0xC090u && addr <= 0xC09Fu) {
        s->card_writes++;
        return;
    }
    if (addr >= 0xC100u && addr <= 0xC1FFu) {
        s->card_writes++;
        return;
    }
    s->mem[addr] = val;
}

static sim_t *sim_new(void)
{
    static sim_t storage;

    memset(&storage, 0, sizeof(storage));
    wpu_a2pico2_slot1_rom_init(&storage.rom);
    storage.card_present = 1;
    storage.intcxrom = 0;
    storage.exp_latch = 0;
    storage.fifo[0] = 0x26u;
    storage.fifo[1] = 0x39u;
    storage.fifo[2] = 0xF4u;
    storage.fifo[3] = 0xCBu;
    /* Internal ROM sentinel at $C180 for INTCXROM tests: returns
     * A=$AA, X=$BB, Y=$CC through its own RTS. */
    fill_template(storage.mem + 0xC180u, 0xAAu, 0xBBu, 0xCCu);
    g_sim = &storage;
    storage.cpu = vrEmu6502New(CPU_W65C02, sim_read, sim_write);
    CHECK(storage.cpu != NULL);
    if (storage.cpu != NULL) {
        vrEmu6502Reset(storage.cpu);
        (void)vrEmu6502InstCycle(storage.cpu);
    }
    return &storage;
}

static void sim_free(sim_t *s)
{
    if (s->cpu != NULL)
        vrEmu6502Destroy(s->cpu);
    s->cpu = NULL;
    g_sim = NULL;
}

static void sim_load(sim_t *s, uint16_t addr, const uint8_t *bytes,
                     size_t len)
{
    size_t i;

    for (i = 0u; i < len; i++)
        s->mem[(uint16_t)(addr + i)] = bytes[i];
}

static uint64_t sim_run(sim_t *s, uint16_t entry, uint16_t halt,
                        uint64_t max_cycles)
{
    vrEmu6502SetPC(s->cpu, entry);
    s->cycles = 0u;
    while (s->cycles < max_cycles) {
        uint16_t pc = vrEmu6502GetPC(s->cpu);
        uint8_t c;

        if (pc == halt)
            break;
        if (s->irq_clear_pc != 0u && pc == s->irq_clear_pc) {
            *vrEmu6502Int(s->cpu) = IntCleared;
            s->irq_clear_pc = 0u;
        }
        c = vrEmu6502InstCycle(s->cpu);
        s->cycles += c;
        if (s->irq_at_cycle != 0u && !s->irq_fired &&
            s->cycles >= s->irq_at_cycle) {
            *vrEmu6502Int(s->cpu) = IntRequested;
            s->irq_fired = 1;
        }
    }
    CHECK(vrEmu6502GetPC(s->cpu) == halt);
    return s->cycles;
}

static uint64_t g_ram_regs_cycles;
static uint64_t g_rom_regs_cycles;
static uint64_t g_fifo3_inline_cycles;
static uint64_t g_res4_inline_cycles;
static uint64_t g_fifo3_sub_cycles;
static uint64_t g_fifo32_loop_cycles;
static uint64_t g_rom_clrrom_cycles;
static uint64_t g_rom_defensive_off_cycles;
static uint64_t g_rom_defensive_on_cycles;

static void test_guest_fixed_and_cycles(void)
{
    sim_t *s = sim_new();
    static const uint8_t call_rom[] = {0x20u, 0x80u, 0xC1u};
    static const uint8_t call_ram[] = {0x20u, 0x00u, 0x04u};
    static const uint8_t call_fifo_sub[] = {0x20u, 0x10u, 0x04u};
    uint8_t fixed[WPU_S1ROM_TEMPLATE_LEN];
    static const uint8_t fifo3[] = {
        0xADu, 0x96u, 0xC0u, 0xADu, 0x96u, 0xC0u, 0xADu, 0x96u, 0xC0u
    };
    static const uint8_t res4[] = {
        0xADu, 0x9Au, 0xC0u, 0xADu, 0x9Bu, 0xC0u,
        0xADu, 0x9Cu, 0xC0u, 0xADu, 0x9Du, 0xC0u
    };
    static const uint8_t fifo_sub[] = {
        0xADu, 0x96u, 0xC0u, 0xADu, 0x96u, 0xC0u,
        0xADu, 0x96u, 0xC0u, 0x60u
    };
    static const uint8_t fifo32_loop[] = {
        0xA0u, 0x00u,             /* LDY #0 */
        0xADu, 0x96u, 0xC0u,       /* LDA $C096 */
        0x99u, 0x00u, 0x05u,       /* STA $0500,Y */
        0xC8u,                   /* INY */
        0xC0u, 0x20u,             /* CPY #32 */
        0xD0u, 0xF5u              /* BNE loop */
    };
    static const uint8_t call_rom_clr[] = {
        0x20u, 0x80u, 0xC1u, 0x2Cu, 0xFFu, 0xCFu
    };
    static const uint8_t defensive[] = {
        0xADu, 0x15u, 0xC0u, /* LDA $C015 */
        0x48u,               /* PHA */
        0x8Du, 0x06u, 0xC0u, /* STA $C006 (INTCXROM off) */
        0x20u, 0x80u, 0xC1u, /* JSR $C180 */
        0x2Cu, 0xFFu, 0xCFu, /* BIT $CFFF (CLRROM) */
        0x68u,               /* PLA */
        0x10u, 0x03u,        /* BPL skip */
        0x8Du, 0x07u, 0xC0u, /* STA $C007 (restore if was on) */
        0x4Cu, 0x73u, 0x03u  /* JMP $0373 (halt) */
    };

    if (s == NULL || s->cpu == NULL)
        return;

    /* RAM code: JSR/LDA/LDX/LDY/RTS = 6+2+2+2+6 = 18 cycles. */
    fill_template(fixed, WPU_S1ROM_FIXED_A, WPU_S1ROM_FIXED_X,
                  WPU_S1ROM_FIXED_Y);
    sim_load(s, 0x0400u, fixed, sizeof(fixed));
    sim_load(s, 0x0310u, call_ram, sizeof(call_ram));
    g_ram_regs_cycles = sim_run(s, 0x0310u, 0x0313u, 100u);
    CHECK(g_ram_regs_cycles == 18u);
    CHECK(vrEmu6502GetAcc(s->cpu) == WPU_S1ROM_FIXED_A);
    CHECK(vrEmu6502GetX(s->cpu) == WPU_S1ROM_FIXED_X);
    CHECK(vrEmu6502GetY(s->cpu) == WPU_S1ROM_FIXED_Y);
    CHECK(s->card_reads == 0u);

    /* Slot ROM template: same instruction bytes and cycle count. */
    sim_load(s, 0x0300u, call_rom, sizeof(call_rom));
    g_rom_regs_cycles = sim_run(s, 0x0300u, 0x0303u, 100u);
    CHECK(g_rom_regs_cycles == 18u);
    CHECK(vrEmu6502GetAcc(s->cpu) == WPU_S1ROM_FIXED_A);
    CHECK(vrEmu6502GetX(s->cpu) == WPU_S1ROM_FIXED_X);
    CHECK(vrEmu6502GetY(s->cpu) == WPU_S1ROM_FIXED_Y);
    CHECK(s->card_reads == WPU_S1ROM_TEMPLATE_LEN);
    CHECK(s->rom.enters == 1u);
    CHECK(s->rom.returns == 1u);
    CHECK(s->rom.pinned == 0u);
    CHECK(s->exp_latch == 1);
    CHECK(s->card_writes == 0u);

    /* Three inline FIFO reads: 3 * LDA abs (4 cycles) = 12 cycles. */
    s->fifo_pos = 0u;
    sim_load(s, 0x0320u, fifo3, sizeof(fifo3));
    g_fifo3_inline_cycles = sim_run(s, 0x0320u, 0x0329u, 100u);
    CHECK(g_fifo3_inline_cycles == 12u);
    CHECK(vrEmu6502GetAcc(s->cpu) == 0xF4u);
    CHECK(s->fifo_pos == 3u);

    /* Four inline result-register reads: 4 * 4 = 16 cycles. */
    sim_load(s, 0x0330u, res4, sizeof(res4));
    g_res4_inline_cycles = sim_run(s, 0x0330u, 0x033Cu, 100u);
    CHECK(g_res4_inline_cycles == 16u);
    CHECK(vrEmu6502GetAcc(s->cpu) == 0xCBu);

    /* Same 3 FIFO reads behind JSR/RTS: 6+12+6 = 24 cycles. */
    s->fifo_pos = 0u;
    sim_load(s, 0x0410u, fifo_sub, sizeof(fifo_sub));
    sim_load(s, 0x0340u, call_fifo_sub, sizeof(call_fifo_sub));
    g_fifo3_sub_cycles = sim_run(s, 0x0340u, 0x0343u, 100u);
    CHECK(g_fifo3_sub_cycles == 24u);

    /* Typical 32-byte SHA-256 FIFO drain loop (LDY/loop/INY/CPY/BNE):
     * 2 + 31*16 + 15 = 513 cycles. */
    s->fifo_pos = 0u;
    sim_load(s, 0x0700u, fifo32_loop, sizeof(fifo32_loop));
    g_fifo32_loop_cycles = sim_run(s, 0x0700u, 0x070Du, 2000u);
    CHECK(g_fifo32_loop_cycles == 513u);

    /* Template + explicit expansion-latch restore (BIT $CFFF): 22. */
    sim_load(s, 0x0350u, call_rom_clr, sizeof(call_rom_clr));
    g_rom_clrrom_cycles = sim_run(s, 0x0350u, 0x0356u, 100u);
    CHECK(g_rom_clrrom_cycles == 22u);
    CHECK(s->exp_latch == 0);

    /* Defensive save/off/call/restore sequence, canonical INTCXROM off:
     * 4+3+4+18+4+4+3 = 40 cycles. */
    s->intcxrom = 0;
    s->exp_latch = 0;
    sim_load(s, 0x0360u, defensive, sizeof(defensive));
    g_rom_defensive_off_cycles = sim_run(s, 0x0360u, 0x0373u, 200u);
    CHECK(g_rom_defensive_off_cycles == 40u);
    CHECK(s->intcxrom == 0);
    CHECK(s->exp_latch == 0);
    CHECK(vrEmu6502GetX(s->cpu) == WPU_S1ROM_FIXED_X);
    CHECK(vrEmu6502GetY(s->cpu) == WPU_S1ROM_FIXED_Y);

    /* Same defensive sequence when INTCXROM was on: branch not taken
     * (+1) and restore STA $C007 (+4) = 43 cycles. */
    s->intcxrom = 1;
    g_rom_defensive_on_cycles = sim_run(s, 0x0360u, 0x0373u, 200u);
    CHECK(g_rom_defensive_on_cycles == 43u);
    CHECK(s->intcxrom == 1);
    CHECK(s->exp_latch == 0);
    CHECK(vrEmu6502GetAcc(s->cpu) == 0x80u);
    CHECK(vrEmu6502GetX(s->cpu) == WPU_S1ROM_FIXED_X);
    CHECK(vrEmu6502GetY(s->cpu) == WPU_S1ROM_FIXED_Y);

    sim_free(s);
}

static void test_guest_mapping_latch_and_absent(void)
{
    sim_t *s = sim_new();
    static const uint8_t latch_probe[] = {
        0x20u, 0x80u, 0xC1u,       /* JSR $C180 (exp_latch=1) */
        0xADu, 0x00u, 0xC8u,       /* LDA $C800 */
        0x8Du, 0x80u, 0x03u,       /* STA $0380 */
        0xADu, 0x00u, 0xC7u,       /* LDA $C700 (exp_latch=7) */
        0x8Du, 0x81u, 0x03u,       /* STA $0381 */
        0xADu, 0x00u, 0xC8u,       /* LDA $C800 -> slot7 marker */
        0x8Du, 0x82u, 0x03u,       /* STA $0382 */
        0x20u, 0x80u, 0xC1u,       /* JSR $C180 (exp_latch=1) */
        0xADu, 0x00u, 0xC8u,       /* LDA $C800 -> card never drives -> FF */
        0x8Du, 0x83u, 0x03u,       /* STA $0383 */
        0x2Cu, 0xFFu, 0xCFu,       /* BIT $CFFF (exp_latch=0) */
        0xA9u, 0xA5u,             /* LDA #$A5 */
        0x8Du, 0x8Fu, 0x03u,       /* STA $038F */
        0x4Cu, 0x26u, 0x03u        /* JMP $0326 (halt) */
    };
    static const uint8_t incx_probe[] = {
        0x20u, 0x80u, 0xC1u,       /* JSR $C180 */
        0x8Du, 0x80u, 0x03u,       /* STA $0380 */
        0x8Eu, 0x81u, 0x03u,       /* STX $0381 */
        0x8Cu, 0x82u, 0x03u,       /* STY $0382 */
        0xA9u, 0xA5u,             /* LDA #$A5 */
        0x8Du, 0x8Fu, 0x03u,       /* STA $038F */
        0x4Cu, 0x51u, 0x03u        /* JMP $0351 (halt) */
    };
    static const uint8_t absent_probe[] = {
        0xADu, 0x90u, 0xC0u,       /* LDA $C090 (ID0) */
        0xC9u, 0x57u,             /* CMP #$57 */
        0xD0u, 0x0Du,             /* BNE fallback ($0374) */
        0xADu, 0x91u, 0xC0u,       /* LDA $C091 (ID1) */
        0xC9u, 0x50u,             /* CMP #$50 */
        0xD0u, 0x06u,             /* BNE fallback */
        0x20u, 0x80u, 0xC1u,       /* JSR $C180 */
        0x4Cu, 0x1Au, 0x06u,       /* JMP store ($061A) */
        0xA9u, 0xF1u,             /* fallback: LDA #$F1 */
        0xA2u, 0xF2u,             /* LDX #$F2 */
        0xA0u, 0xF3u,             /* LDY #$F3 */
        0x8Du, 0x80u, 0x03u,       /* store: STA $0380 */
        0x8Eu, 0x81u, 0x03u,       /* STX $0381 */
        0x8Cu, 0x82u, 0x03u,       /* STY $0382 */
        0xA9u, 0xA5u,             /* LDA #$A5 */
        0x8Du, 0x8Fu, 0x03u,       /* STA $038F */
        0x4Cu, 0x28u, 0x06u        /* JMP $0628 (halt) */
    };

    if (s == NULL || s->cpu == NULL)
        return;

    /* Reading $C180 selects slot 1 for the $C800 expansion window; the
     * card's $C800 is undriven (FF), and $CFFF clears the latch. */
    sim_load(s, 0x0300u, latch_probe, sizeof(latch_probe));
    (void)sim_run(s, 0x0300u, 0x0326u, 1000u);
    CHECK(s->mem[0x0380] == 0xFFu);
    CHECK(s->mem[0x0381] == 0xEAu);
    CHECK(s->mem[0x0382] == 0x77u);
    CHECK(s->mem[0x0383] == 0xFFu);
    CHECK(s->mem[0x038Fu] == 0xA5u);
    CHECK(s->exp_latch == 0);
    CHECK(s->card_reads == 2u * WPU_S1ROM_TEMPLATE_LEN);
    CHECK(s->rom.enters == 2u);
    CHECK(s->rom.returns == 2u);

    /* INTCXROM on hides the card: internal ROM answers $C180, the card
     * sees no reads and no snapshot pin changes.  Clearing INTCXROM
     * restores the card template. */
    s->card_reads = 0u;
    s->internal_reads = 0u;
    s->exp_latch = 0;
    s->intcxrom = 1;
    sim_load(s, 0x0340u, incx_probe, sizeof(incx_probe));
    (void)sim_run(s, 0x0340u, 0x0351u, 1000u);
    CHECK(s->mem[0x0380] == 0xAAu);
    CHECK(s->mem[0x0381] == 0xBBu);
    CHECK(s->mem[0x0382] == 0xCCu);
    CHECK(s->card_reads == 0u);
    CHECK(s->internal_reads >= 3u);
    CHECK(s->rom.enters == 2u);
    CHECK(s->rom.returns == 2u);
    CHECK(s->rom.pinned == 0u);
    CHECK(s->exp_latch == 0);
    CHECK(s->mem[0x038Fu] == 0xA5u);

    s->intcxrom = 0;
    sim_load(s, 0x0340u, incx_probe, sizeof(incx_probe));
    (void)sim_run(s, 0x0340u, 0x0351u, 1000u);
    CHECK(s->mem[0x0380] == WPU_S1ROM_FIXED_A);
    CHECK(s->mem[0x0381] == WPU_S1ROM_FIXED_X);
    CHECK(s->mem[0x0382] == WPU_S1ROM_FIXED_Y);
    CHECK(s->card_reads == WPU_S1ROM_TEMPLATE_LEN);
    CHECK(s->rom.enters == 3u);
    CHECK(s->rom.returns == 3u);
    CHECK(s->exp_latch == 1);

    /* Absent card: ID probe fails and the stock fallback path runs with
     * zero card reads. */
    s->card_present = 0;
    s->card_reads = 0u;
    sim_load(s, 0x0600u, absent_probe, sizeof(absent_probe));
    (void)sim_run(s, 0x0600u, 0x0628u, 1000u);
    CHECK(s->mem[0x0380] == 0xF1u);
    CHECK(s->mem[0x0381] == 0xF2u);
    CHECK(s->mem[0x0382] == 0xF3u);
    CHECK(s->card_reads == 0u);
    CHECK(s->mem[0x038Fu] == 0xA5u);

    /* Present card: same probe uses the bounded template. */
    s->card_present = 1;
    s->card_reads = 0u;
    sim_load(s, 0x0600u, absent_probe, sizeof(absent_probe));
    (void)sim_run(s, 0x0600u, 0x0628u, 1000u);
    CHECK(s->mem[0x0380] == WPU_S1ROM_FIXED_A);
    CHECK(s->mem[0x0381] == WPU_S1ROM_FIXED_X);
    CHECK(s->mem[0x0382] == WPU_S1ROM_FIXED_Y);
    CHECK(s->card_reads == WPU_S1ROM_TEMPLATE_LEN);

    sim_free(s);
}

static void test_guest_irq_and_pinned_snapshot(void)
{
    sim_t *s = sim_new();
    /* Caller precondition (KERN-01): SEI held across each JSR $C180, so
     * the IRQ below can only fire after the outer call has fully
     * returned (and its pending snapshot committed) — never mid-template. */
    static const uint8_t main_prog[] = {
        0x78u,                   /* SEI */
        0x20u, 0x80u, 0xC1u,     /* JSR $C180 (outer call) */
        0x58u,                   /* CLI */
        0x8Du, 0x80u, 0x05u,     /* STA $0580 */
        0x8Eu, 0x81u, 0x05u,     /* STX $0581 */
        0x8Cu, 0x82u, 0x05u,     /* STY $0582 */
        0x78u,                   /* SEI */
        0x20u, 0x80u, 0xC1u,     /* JSR $C180 (second call) */
        0x58u,                   /* CLI */
        0x8Du, 0x90u, 0x05u,     /* STA $0590 */
        0x8Eu, 0x91u, 0x05u,     /* STX $0591 */
        0x8Cu, 0x92u, 0x05u,     /* STY $0592 */
        0x4Cu, 0x1Du, 0x03u      /* JMP $031D (halt) */
    };
    static const uint8_t irq_prog[] = {
        0x48u,                   /* PHA */
        0xDAu,                   /* PHX */
        0x5Au,                   /* PHY */
        0x20u, 0x80u, 0xC1u,     /* JSR $C180 (nested call) */
        0x8Du, 0x10u, 0x05u,     /* STA $0510 */
        0x8Eu, 0x11u, 0x05u,     /* STX $0511 */
        0x8Cu, 0x12u, 0x05u,     /* STY $0512 */
        0x7Au,                   /* PLY */
        0xFAu,                   /* PLX */
        0x68u,                   /* PLA */
        0x40u                    /* RTI */
    };

    if (s == NULL || s->cpu == NULL)
        return;

    fill_template(s->publish_template, 0xDEu, 0xADu, 0xBEu);
    s->publish_at_addr = 0xC181u; /* publish after outer entry pin */
    s->publish_done = 0;
    s->irq_at_cycle = 22u;         /* SEI(2)+JSR/template(18)+CLI(2): fires just after CLI */
    s->irq_clear_pc = 0x0400u;
    s->mem[0xFFFEu] = 0x00u;
    s->mem[0xFFFFu] = 0x04u;
    sim_load(s, 0x0300u, main_prog, sizeof(main_prog));
    sim_load(s, 0x0400u, irq_prog, sizeof(irq_prog));
    (void)sim_run(s, 0x0300u, 0x031Du, 2000u);

    CHECK(s->irq_fired == 1);
    CHECK(s->publish_done == 1);
    /* Outer call observed the old snapshot; the IRQ fired only after
     * CLI, by which time the pending snapshot had committed at the
     * outer RTS, so the nested handler call observes the new one. */
    CHECK(s->mem[0x0510] == 0xDEu);
    CHECK(s->mem[0x0511] == 0xADu);
    CHECK(s->mem[0x0512] == 0xBEu);
    CHECK(s->mem[0x0580] == WPU_S1ROM_FIXED_A);
    CHECK(s->mem[0x0581] == WPU_S1ROM_FIXED_X);
    CHECK(s->mem[0x0582] == WPU_S1ROM_FIXED_Y);
    /* Pending snapshot committed at the outer RTS, before the IRQ. */
    CHECK(s->mem[0x0590] == 0xDEu);
    CHECK(s->mem[0x0591] == 0xADu);
    CHECK(s->mem[0x0592] == 0xBEu);
    CHECK(s->rom.active_generation == 2u);
    CHECK(s->rom.enters == 3u);
    CHECK(s->rom.returns == 3u);
    CHECK(s->rom.publishes_pending == 1u);
    CHECK(s->rom.publishes_committed == 1u);
    CHECK(s->rom.pinned == 0u);
    CHECK(s->rom.pending_valid == 0u);

    /* Reset returns to fixed baseline for the next call. */
    wpu_a2pico2_slot1_rom_reset(&s->rom);
    s->irq_at_cycle = 0u;
    sim_load(s, 0x0300u, main_prog, sizeof(main_prog));
    (void)sim_run(s, 0x0300u, 0x031Du, 2000u);
    CHECK(s->mem[0x0510] == 0xDEu); /* handler did not run after reset (irq_at_cycle=0) */
    CHECK(s->mem[0x0580] == WPU_S1ROM_FIXED_A);
    CHECK(s->mem[0x0590] == WPU_S1ROM_FIXED_A);
    CHECK(s->mem[0x0591] == WPU_S1ROM_FIXED_X);
    CHECK(s->mem[0x0592] == WPU_S1ROM_FIXED_Y);
    CHECK(s->rom.pinned == 0u);

    sim_free(s);
}

int main(void)
{
    test_validation_and_baseline();
    test_pin_publication_and_nested_callers();
    test_pin_dummy_read_boundaries();
    test_guest_fixed_and_cycles();
    test_guest_mapping_latch_and_absent();
    test_guest_irq_and_pinned_snapshot();
    printf("test_wpu_a2pico2_slot1_rom: %d checks, %d failures\n",
           checks, failures);
    printf("slot1rom cycles: ram_regs=%llu rom_regs=%llu fifo3_inline=%llu "
           "res4_inline=%llu fifo3_sub=%llu fifo32_loop=%llu "
           "rom_clrrom=%llu rom_defensive_off=%llu rom_defensive_on=%llu\n",
           (unsigned long long)g_ram_regs_cycles,
           (unsigned long long)g_rom_regs_cycles,
           (unsigned long long)g_fifo3_inline_cycles,
           (unsigned long long)g_res4_inline_cycles,
           (unsigned long long)g_fifo3_sub_cycles,
           (unsigned long long)g_fifo32_loop_cycles,
           (unsigned long long)g_rom_clrrom_cycles,
           (unsigned long long)g_rom_defensive_off_cycles,
           (unsigned long long)g_rom_defensive_on_cycles);
    return failures == 0 ? 0 : 1;
}

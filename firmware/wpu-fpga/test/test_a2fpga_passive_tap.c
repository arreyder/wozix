/*
 * test_a2fpga_passive_tap.c — cross-validation harness for the passive,
 * cycle-timestamped bus tap (A2-1862, GitHub #18).
 *
 * Real bus traces: a hand-assembled 65C02 program runs on the vendored
 * cycle-stepped vrEmu6502 core (the same core tools/a2emu65 is built on)
 * and every bus cycle is offered to the tap as raw pin levels. Retained
 * a2trace_v1 corpora (A2-1590/1593/... bridge captures) can additionally
 * be replayed with --corpus.
 *
 * Sections:
 *   A. 100% observable-event parity on the real trace (and the HOST-only
 *      oracle SYNC path vs the no-oracle silicon-shaped path)
 *   B. filter selectivity matrix: 100% selection parity against an
 *      independent predicate (address range, R/W polarity, slot
 *      $C080+/$C100+ decode, flag masks, trigger off/only/window)
 *   C. overflow behavior: counter, sticky flag, exact surviving deltas
 *   D. ring integrity across wraps + byte-identical differential
 *      serialization against the A2-1559 a2f_capture_t model
 *   E. retained a2trace_v1 corpus replay -> byte-identical re-encode
 *   F. deterministic golden vectors for rtl/tb_a2fpga_passive_tap.v
 *
 * HOST / MODEL evidence only. No RTL is simulated here and no synthesis
 * is claimed: the RTL reference is rtl/a2fpga_passive_tap.v.
 */
#define VR_EMU_6502_STATIC
#include "vrEmu6502.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a2fpga_capture.h"
#include "a2fpga_passive_tap.h"
#include "a2fpga_replay.h"
#include "vr6502_fixture.h"

static int failures;
static int checks;

#define CHECK(cond, msg)                                                \
    do {                                                                \
        checks++;                                                       \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));      \
        }                                                               \
    } while (0)

#define REF_MAX 4096u

typedef struct {
    uint32_t cycle;
    uint16_t addr;
    uint8_t  data;
    uint8_t  flags_phys; /* WRITE|IOSEL|DEVSEL|IRQ|RESET */
    uint8_t  is_fetch;   /* emulator-oracle opcode fetch */
} ref_ev_t;

static uint8_t g_mem[65536];
static uint32_t g_cycle;
static VrEmu6502 *g_cpu;
static int g_irq_arm;
static int g_irq_raised;
static int g_rti_seen;
static uint32_t g_rti_cycle;
static unsigned g_fetches;
static uint16_t g_fetch_addrs[REF_MAX];
static size_t g_fetch_len;

static ref_ev_t g_ref[REF_MAX];
static size_t g_ref_len;

static a2f_tap_record_t g_ring[8192];
static a2f_tap_t g_tap;

/* Hand-assembled program (same as the A2-1588 bridge test). Body is
 * linked for $0306 (six prologue bytes). */
static const uint8_t g_prog[] = {
    0xA9, 0x10,       /* $0306 LDA #$10     */
    0x8D, 0x30, 0xC0, /* $0308 STA $C030    */
    0xA9, 0x00,       /* $030B LDA #$00     */
    0x8D, 0x00, 0x20, /* $030D STA $2000    */
    0xA2, 0x05,       /* $0310 LDX #$05     */
    0xBD, 0x00, 0xC0, /* $0312 LDA $C000,X  */
    0x9D, 0x10, 0x20, /* $0315 STA $2010,X  */
    0xCA,             /* $0318 DEX          */
    0xD0, 0xF7,       /* $0319 BNE $0312    */
    0x58,             /* $031B CLI          */
    0x4C, 0x1C, 0x03  /* $031C JMP $031C    */
};

static const uint8_t g_handler[] = {
    0x48,             /* $0400 PHA          */
    0xAD, 0x00, 0xC4, /* $0401 LDA $C400    */
    0x8D, 0x20, 0x20, /* $0404 STA $2020    */
    0x68,             /* $0407 PLA          */
    0x40              /* $0408 RTI          */
};

/* IRQ-free program for the optional a2emu65 cross-check. */
static const uint8_t g_prog2[] = {
    0xA9, 0x10,       /* $0306 LDA #$10     */
    0x8D, 0x30, 0xC0, /* $0308 STA $C030    */
    0xAD, 0x00, 0xC0, /* $030B LDA $C000    */
    0x8D, 0x10, 0x20, /* $030D STA $2010    */
    0x4C, 0x80, 0x07  /* $0310 JMP $0780    */
};

static void ref_reset(void)
{
    g_ref_len = 0;
    g_fetch_len = 0;
}

static void ref_add(uint32_t cycle, uint16_t addr, uint8_t data,
                    uint8_t flags_phys, uint8_t is_fetch)
{
    if (g_ref_len < REF_MAX) {
        g_ref[g_ref_len].cycle = cycle;
        g_ref[g_ref_len].addr = addr;
        g_ref[g_ref_len].data = data;
        g_ref[g_ref_len].flags_phys = flags_phys;
        g_ref[g_ref_len].is_fetch = is_fetch;
        g_ref_len++;
    }
}

static void tap_bus(uint16_t addr, uint8_t data, int is_write)
{
    a2f_tap_pins_t pins;
    uint8_t flags_phys = 0;
    int is_fetch = 0;

    if (g_cpu == NULL) {
        return; /* vrEmu6502New() reads the reset vector pre-assignment */
    }
    if (is_write) {
        flags_phys |= A2F_FLAG_WRITE;
    } else if (vrEmu6502GetOpcodeCycle(g_cpu) == 0 &&
               addr == vrEmu6502GetCurrentOpcodeAddr(g_cpu)) {
        is_fetch = 1;
    }
    if (addr >= 0xC000u && addr <= 0xCFFFu) {
        flags_phys |= A2F_FLAG_IOSEL;
    }
    if (addr >= 0xC400u && addr <= 0xC4FFu) {
        flags_phys |= A2F_FLAG_DEVSEL;
    }
    if (*vrEmu6502Int(g_cpu) == IntRequested) {
        flags_phys |= A2F_FLAG_IRQ;
    }

    pins.addr = addr;
    pins.data = data;
    pins.rw_pin = is_write ? A2F_RW_PIN_WRITE : A2F_RW_PIN_READ;
    pins.ioselect = (uint8_t)((flags_phys & A2F_FLAG_IOSEL) ? 1u : 0u);
    pins.devsel = (uint8_t)((flags_phys & A2F_FLAG_DEVSEL) ? 1u : 0u);
    pins.irq = (uint8_t)((flags_phys & A2F_FLAG_IRQ) ? 1u : 0u);
    pins.res = 0u;

    ref_add(g_cycle, addr, data, flags_phys, (uint8_t)is_fetch);
    (void)a2f_tap_sample(&g_tap, g_cycle, &pins, (uint8_t)is_fetch);

    if (is_fetch) {
        g_fetches++;
        if (g_fetch_len < REF_MAX) {
            g_fetch_addrs[g_fetch_len++] = addr;
        }
        if (data == 0x58u) {
            g_irq_arm = 1;
        }
        if (data == 0x40u) {
            g_rti_seen = 1;
            g_rti_cycle = g_cycle;
        }
    }
}

static uint8_t bus_read(uint16_t addr, bool isDbg)
{
    uint8_t v;

    if (addr == 0xC400u) {
        v = 0x5Au;
        if (!isDbg && g_cpu != NULL && *vrEmu6502Int(g_cpu) == IntRequested) {
            *vrEmu6502Int(g_cpu) = IntCleared;
        }
    } else if ((addr & 0xFF00u) == 0xC000u) {
        v = (addr == 0xC000u) ? 0xB3u : 0x00u;
    } else {
        v = g_mem[addr];
    }
    if (!isDbg) {
        tap_bus(addr, v, 0);
    }
    return v;
}

static void bus_write(uint16_t addr, uint8_t val)
{
    if ((addr & 0xF000u) != 0xC000u) {
        g_mem[addr] = val;
    }
    tap_bus(addr, val, 1);
}

static void fixture_init(const uint8_t *body, size_t body_len)
{
    memset(g_mem, 0, sizeof(g_mem));
    memcpy(g_mem + 0x0400, g_handler, sizeof(g_handler));
    g_mem[0xFFFE] = 0x00;
    g_mem[0xFFFF] = 0x04;

    g_cycle = 0;
    g_irq_arm = 0;
    g_irq_raised = 0;
    g_rti_seen = 0;
    g_rti_cycle = 0;
    g_fetches = 0;
    ref_reset();

    g_cpu = vrEmu6502New(CPU_W65C02, bus_read, bus_write);
    vrEmu6502SetPC(g_cpu, vr6502_fixture_load(g_mem, 0x0300, body, body_len));
}

#define FIXTURE_MAX_TICKS 4000u
#define FIXTURE_RTI_SLACK 24u

/* Run the IRQ program to one RTI plus a small drain window. */
static void fixture_run(const a2f_tap_filter_t *filter, size_t capacity,
                        int oracle)
{
    uint32_t i;

    fixture_init(g_prog, sizeof(g_prog));
    CHECK(a2f_tap_init(&g_tap, g_ring, capacity, filter) == 0, "tap init");
    a2f_tap_set_oracle_sync(&g_tap, oracle);
    for (i = 0; i < FIXTURE_MAX_TICKS; i++) {
        g_cycle = i;
        if (g_irq_arm && !g_irq_raised) {
            *vrEmu6502Int(g_cpu) = IntRequested;
            g_irq_raised = 1;
            g_irq_arm = 0;
        }
        vrEmu6502Tick(g_cpu);
        if (g_rti_seen && g_cycle > g_rti_cycle + FIXTURE_RTI_SLACK) {
            break;
        }
    }
    vrEmu6502Destroy(g_cpu);
    g_cpu = NULL;
}

/* ------------------------------------------------------------------ */
/* Independent reference predicate (deliberately re-implemented)      */
/* ------------------------------------------------------------------ */

static int ref_slot_passes(const a2f_tap_filter_t *f, uint16_t addr)
{
    int io, rom;

    if (f->slot_mode == A2F_TAP_SLOT_OFF) {
        return 1;
    }
    if (f->slot == 0xFFu) {
        io = (addr >= 0xC080u && addr <= 0xC0FFu);
        rom = (addr >= 0xC100u && addr <= 0xC7FFu);
    } else {
        io = (addr >= 0xC080u + 16u * f->slot &&
              addr <= 0xC08Fu + 16u * f->slot);
        rom = 0;
        if (f->slot >= 1u && f->slot <= 7u) {
            rom = (addr >= 0xC100u + 256u * (f->slot - 1u) &&
                   addr <= 0xC1FFu + 256u * (f->slot - 1u));
        }
    }
    switch (f->slot_mode) {
    case A2F_TAP_SLOT_IO:
        return io;
    case A2F_TAP_SLOT_ROM:
        return rom;
    case A2F_TAP_SLOT_IO_OR_ROM:
        return io || rom;
    default:
        return 1;
    }
}

static int ref_filter_passes(const a2f_tap_filter_t *f, uint16_t addr,
                             uint8_t flags)
{
    if (f->addr_filter_en && (addr < f->addr_lo || addr > f->addr_hi)) {
        return 0;
    }
    if (f->rw_mode == A2F_TAP_RW_READ_ONLY && A2F_EV_IS_WRITE(flags)) {
        return 0;
    }
    if (f->rw_mode == A2F_TAP_RW_WRITE_ONLY && !A2F_EV_IS_WRITE(flags)) {
        return 0;
    }
    if (!ref_slot_passes(f, addr)) {
        return 0;
    }
    if ((flags & f->required_mask) != (f->required_value & f->required_mask)) {
        return 0;
    }
    return 1;
}

typedef struct {
    ref_ev_t sel[REF_MAX];
    size_t   count;
    uint64_t seen, filtered, captured, trigger_hits;
} ref_result_t;

static void ref_select(const a2f_tap_filter_t *f, int oracle,
                       ref_result_t *out)
{
    uint32_t window = 0;
    size_t i;

    memset(out, 0, sizeof(*out));
    out->seen = g_ref_len;
    for (i = 0; i < g_ref_len; i++) {
        uint8_t flags = g_ref[i].flags_phys;
        int trig;

        if (oracle && g_ref[i].is_fetch) {
            flags |= A2F_FLAG_SYNC;
        }
        if (!ref_filter_passes(f, g_ref[i].addr, flags)) {
            continue;
        }
        trig = (f->trigger_mask != 0u) &&
               ((flags & f->trigger_mask) ==
                (f->trigger_value & f->trigger_mask));
        if (trig) {
            out->trigger_hits++;
        }
        if (f->trigger_mode == A2F_TRIG_ONLY && !trig) {
            continue;
        }
        if (f->trigger_mode == A2F_TRIG_WINDOW) {
            if (trig) {
                window = f->window_events;
            }
            if (window == 0u) {
                continue;
            }
            window--;
        }
        out->sel[out->count].cycle = g_ref[i].cycle;
        out->sel[out->count].addr = g_ref[i].addr;
        out->sel[out->count].data = g_ref[i].data;
        out->sel[out->count].flags_phys = flags;
        out->sel[out->count].is_fetch = 0;
        out->count++;
        out->captured++;
    }
    out->filtered = out->seen - out->captured;
}

static void compare_tap_to_ref(const ref_result_t *r, const char *name)
{
    size_t i;
    char msg[128];

    snprintf(msg, sizeof(msg), "%s: captured count", name);
    CHECK((uint64_t)a2f_tap_count(&g_tap) == r->count, msg);
    snprintf(msg, sizeof(msg), "%s: seen count", name);
    CHECK(g_tap.seen == r->seen, msg);
    snprintf(msg, sizeof(msg), "%s: filtered count", name);
    CHECK(g_tap.filtered_out == r->filtered, msg);
    snprintf(msg, sizeof(msg), "%s: captured counter", name);
    CHECK(g_tap.captured == r->captured, msg);
    snprintf(msg, sizeof(msg), "%s: trigger hits", name);
    CHECK(g_tap.trigger_hits == r->trigger_hits, msg);
    for (i = 0; i < r->count && i < a2f_tap_count(&g_tap); i++) {
        a2f_tap_record_t rec;
        CHECK(a2f_tap_get(&g_tap, i, &rec) == 0, "tap get");
        snprintf(msg, sizeof(msg), "%s: rec %u cycle", name,
                 (unsigned)i);
        CHECK(rec.cycle == r->sel[i].cycle, msg);
        snprintf(msg, sizeof(msg), "%s: rec %u addr", name, (unsigned)i);
        CHECK(rec.address == r->sel[i].addr, msg);
        snprintf(msg, sizeof(msg), "%s: rec %u data", name, (unsigned)i);
        CHECK(rec.data == r->sel[i].data, msg);
        snprintf(msg, sizeof(msg), "%s: rec %u flags", name, (unsigned)i);
        CHECK(rec.flags == r->sel[i].flags_phys, msg);
    }
}

/* ------------------------------------------------------------------ */
/* A. observable-event parity on the real trace                        */
/* ------------------------------------------------------------------ */

static void section_a(void)
{
    static const a2f_tap_filter_t all = {0};
    ref_result_t ref;
    size_t i;

    printf("-- A: observable-event parity (vrEmu6502 real trace)\n");

    fixture_run(&all, 8192u, 0);
    CHECK(g_ref_len > 0u, "fixture produced bus cycles");
    CHECK(g_fetches > 0u, "fixture fetched opcodes");
    CHECK(g_rti_seen, "fixture reached RTI");
    ref_select(&all, 0, &ref);
    compare_tap_to_ref(&ref, "silicon-path");
    CHECK(g_tap.oracle_sync_used == 0u, "no SYNC without the oracle path");
    for (i = 0; i < a2f_tap_count(&g_tap); i++) {
        a2f_tap_record_t rec;
        (void)a2f_tap_get(&g_tap, i, &rec);
        CHECK((rec.flags & A2F_FLAG_SYNC) == 0u, "record has no SYNC bit");
        CHECK((rec.flags & A2F_FLAG_MARKER) == 0u, "record has no MARKER");
        CHECK(a2f_tap_flags_observable(rec.flags, 0) == 1,
              "record flags observable");
        /* raw pin -> normalized -> raw pin round trip per record */
        CHECK(a2f_flags_to_rw_pin(rec.flags) ==
                  ((rec.flags & A2F_FLAG_WRITE) ? A2F_RW_PIN_WRITE
                                                : A2F_RW_PIN_READ),
              "rw round trip");
    }

    /* Oracle path: SYNC appears exactly on the emulator's opcode fetches
     * and only when explicitly enabled. */
    fixture_run(&all, 8192u, 1);
    ref_select(&all, 1, &ref);
    compare_tap_to_ref(&ref, "oracle-path");
    CHECK(g_tap.oracle_sync_used == (uint64_t)g_fetches,
          "oracle SYNC count == fetch count");
    {
        unsigned syncs = 0;
        for (i = 0; i < a2f_tap_count(&g_tap); i++) {
            a2f_tap_record_t rec;
            (void)a2f_tap_get(&g_tap, i, &rec);
            if ((rec.flags & A2F_FLAG_SYNC) != 0u) {
                syncs++;
            }
        }
        CHECK(syncs == g_fetches, "SYNC records == fetches");
    }

    /* IOSEL/DEVSEL replica decode agrees with the address classes. */
    for (i = 0; i < a2f_tap_count(&g_tap); i++) {
        a2f_tap_record_t rec;
        (void)a2f_tap_get(&g_tap, i, &rec);
        CHECK(((rec.flags & A2F_FLAG_IOSEL) != 0u) ==
                  (rec.address >= 0xC000u && rec.address <= 0xCFFFu),
              "IOSEL class");
        CHECK(((rec.flags & A2F_FLAG_DEVSEL) != 0u) ==
                  (rec.address >= 0xC400u && rec.address <= 0xC4FFu),
              "DEVSEL class");
    }
}

/* ------------------------------------------------------------------ */
/* B. filter selectivity matrix                                        */
/* ------------------------------------------------------------------ */

static void section_b(void)
{
    static const a2f_tap_filter_t matrix[] = {
        /* addr range $0300-$03FF */
        {1, 0x0300, 0x03FF, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        /* addr range $C000-$C0FF */
        {1, 0xC000, 0xC0FF, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        /* read-only */
        {0, 0, 0, A2F_TAP_RW_READ_ONLY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        /* write-only */
        {0, 0, 0, A2F_TAP_RW_WRITE_ONLY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        /* slot 4 I/O $C0C0-$C0CF */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_IO, 4, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        /* slot 4 ROM $C400-$C4FF */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_ROM, 4, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        /* slot 4 I/O or ROM */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_IO_OR_ROM, 4, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        /* any slot I/O $C080-$C0FF */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_IO, 0xFF, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        /* required IOSEL */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, A2F_FLAG_IOSEL,
         A2F_FLAG_IOSEL, A2F_TRIG_OFF, 0, 0, 0},
        /* required DEVSEL */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, A2F_FLAG_DEVSEL,
         A2F_FLAG_DEVSEL, A2F_TRIG_OFF, 0, 0, 0},
        /* required IRQ */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, A2F_FLAG_IRQ,
         A2F_FLAG_IRQ, A2F_TRIG_OFF, 0, 0, 0},
        /* write-only in $C000-$C0FF */
        {1, 0xC000, 0xC0FF, A2F_TAP_RW_WRITE_ONLY, A2F_TAP_SLOT_OFF, 0, 0,
         0, A2F_TRIG_OFF, 0, 0, 0},
        /* trigger only on SYNC (oracle on) */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_ONLY, A2F_FLAG_SYNC, A2F_FLAG_SYNC, 0},
        /* trigger window of 5 on IOSEL */
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_WINDOW, A2F_FLAG_IOSEL, A2F_FLAG_IOSEL, 5},
    };
    static const int oracle_for[sizeof(matrix) / sizeof(matrix[0])] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0};
    size_t n = sizeof(matrix) / sizeof(matrix[0]);
    size_t i;

    printf("-- B: filter selectivity matrix (%u configs)\n", (unsigned)n);
    for (i = 0; i < n; i++) {
        ref_result_t ref;
        char name[64];

        snprintf(name, sizeof(name), "filter[%u]", (unsigned)i);
        fixture_run(&matrix[i], 8192u, oracle_for[i]);
        ref_select(&matrix[i], oracle_for[i], &ref);
        compare_tap_to_ref(&ref, name);
    }

    /* Slot-decode helper edge cases (machine-checked map). */
    {
        uint16_t lo, hi;
        CHECK(a2f_slot_io_lo(0, &lo, &hi) == 0 && lo == 0xC080u &&
                  hi == 0xC08Fu, "slot 0 I/O");
        CHECK(a2f_slot_io_lo(4, &lo, &hi) == 0 && lo == 0xC0C0u &&
                  hi == 0xC0CFu, "slot 4 I/O");
        CHECK(a2f_slot_io_lo(7, &lo, &hi) == 0 && lo == 0xC0F0u &&
                  hi == 0xC0FFu, "slot 7 I/O");
        CHECK(a2f_slot_io_lo(8, &lo, &hi) == -1, "slot 8 rejected");
        CHECK(a2f_slot_rom_lo(1, &lo, &hi) == 0 && lo == 0xC100u &&
                  hi == 0xC1FFu, "slot 1 ROM");
        CHECK(a2f_slot_rom_lo(4, &lo, &hi) == 0 && lo == 0xC400u &&
                  hi == 0xC4FFu, "slot 4 ROM");
        CHECK(a2f_slot_rom_lo(7, &lo, &hi) == 0 && lo == 0xC700u &&
                  hi == 0xC7FFu, "slot 7 ROM");
        CHECK(a2f_slot_rom_lo(0, &lo, &hi) == -1, "slot 0 has no ROM");
        CHECK(a2f_addr_is_slot_io(0xC0C5u, 4) == 1, "addr slot IO");
        CHECK(a2f_addr_is_slot_io(0xC0C5u, 5) == 0, "addr slot IO other");
        CHECK(a2f_addr_is_slot_rom(0xC4FFu, 4) == 1, "addr slot ROM");
        CHECK(a2f_addr_is_slot_rom(0xC500u, 4) == 0, "addr slot ROM other");
    }
}

/* ------------------------------------------------------------------ */
/* C. overflow behavior                                                */
/* ------------------------------------------------------------------ */

static void section_c(void)
{
    static const a2f_tap_filter_t all = {0};
    a2f_tap_record_t ring[8];
    a2f_tap_t tap;
    a2f_event_t ev[8];
    a2f_header_t hdr;
    a2f_replay_stats_t stats;
    uint8_t wire[A2F_HEADER_SIZE + 8u * A2F_RECORD_SIZE];
    size_t i;

    printf("-- C: overflow behavior\n");
    CHECK(a2f_tap_init(&tap, ring, 8u, &all) == 0, "small tap init");
    for (i = 0; i < 100u; i++) {
        a2f_tap_pins_t pins;
        memset(&pins, 0, sizeof(pins));
        pins.addr = (uint16_t)(0x1000u + i);
        pins.data = (uint8_t)i;
        pins.rw_pin = A2F_RW_PIN_READ;
        CHECK(a2f_tap_sample(&tap, (uint32_t)(i * 3u), &pins, 0u) ==
                  A2F_TAP_CAPTURED,
              "sample captured");
    }
    CHECK(a2f_tap_count(&tap) == 8u, "ring holds capacity");
    CHECK(a2f_tap_overflow_count(&tap) == 92u, "overflow count");
    CHECK(a2f_tap_overflow_sticky(&tap) == 1, "overflow sticky");
    CHECK(tap.captured == 100u, "captured ever");
    CHECK(tap.seen == 100u && tap.filtered_out == 0u, "seen/filtered");
    /* Survivors are records 92..99; deltas stay exact across the
     * overwrite thanks to the eviction shadow. */
    CHECK(a2f_tap_drain(&tap, ev, 8u) == 8, "drain count");
    for (i = 0; i < 8u; i++) {
        CHECK(ev[i].delta_cycles == 3u, "survivor delta exact");
        CHECK(ev[i].address == (uint16_t)(0x1000u + 92u + i),
              "survivor order");
    }
    a2f_tap_header(&tap, &hdr);
    CHECK(hdr.dropped == 92u && hdr.recorded == 8u, "header counts");
    CHECK(hdr.total_cycles == 24u, "header total cycles");
    CHECK(a2f_tap_serialize(&tap, wire, sizeof(wire), NULL) == 0,
          "serialize");
    CHECK(a2f_replay_decode(wire, sizeof(wire), NULL, 0u, &stats) == 0,
          "decode");
    CHECK(stats.records == 8u && stats.dropped == 92u &&
              stats.total_cycles == 24u,
          "decode header parity");

    /* Filtered gaps accumulate into the next captured delta. */
    CHECK(a2f_tap_init(&tap, ring, 8u, &all) == 0, "gap tap init");
    for (i = 0; i < 20u; i++) {
        a2f_tap_pins_t pins;
        memset(&pins, 0, sizeof(pins));
        pins.addr = (uint16_t)(0x2000u + i);
        pins.data = 0u;
        pins.rw_pin = A2F_RW_PIN_READ;
        /* capture only odd cycles: cycles 0,2,4,... */
        if ((i % 2u) == 0u) {
            (void)a2f_tap_sample(&tap, (uint32_t)i, &pins, 0u);
        }
    }
    CHECK(a2f_tap_count(&tap) == 8u, "gap ring");
    CHECK(a2f_tap_overflow_count(&tap) == 2u, "gap overflow");
    CHECK(a2f_tap_drain(&tap, ev, 8u) == 8, "gap drain");
    CHECK(ev[0].delta_cycles == 2u && ev[7].delta_cycles == 2u,
          "gap deltas");
}

/* ------------------------------------------------------------------ */
/* D. ring integrity + differential vs a2f_capture_t                  */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t cycle;
    uint16_t addr;
    uint8_t  data;
    uint8_t  flags;
} syn_ev_t;

static uint32_t g_lcg = 0x12345678u;

static uint32_t lcg_next(void)
{
    g_lcg = g_lcg * 1664525u + 1013904223u;
    return g_lcg;
}

static void make_stream(syn_ev_t *out, size_t n, int wrap_cycles)
{
    uint32_t cycle = wrap_cycles ? 0xFFFFFF00u : 0u;
    size_t i;

    g_lcg = 0x12345678u;
    for (i = 0; i < n; i++) {
        uint32_t r = lcg_next();
        out[i].cycle = cycle;
        cycle += 1u + (r % 7u);
        out[i].addr = (uint16_t)(r >> 8);
        out[i].data = (uint8_t)(r >> 24);
        out[i].flags = 0u;
        if ((r & 0x10000u) != 0u) {
            out[i].flags |= A2F_FLAG_WRITE;
        }
        if ((r & 0x20000u) != 0u) {
            out[i].flags |= A2F_FLAG_IRQ;
        }
        if ((r & 0x40000u) != 0u) {
            out[i].flags |= A2F_FLAG_IOSEL;
        }
        if ((r & 0x80000u) != 0u) {
            out[i].flags |= A2F_FLAG_DEVSEL;
        }
    }
}

static void section_d(void)
{
    static const a2f_tap_filter_t configs[] = {
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        {1, 0x1000, 0x2000, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_OFF, 0, 0, 0},
        {0, 0, 0, A2F_TAP_RW_ANY, A2F_TAP_SLOT_OFF, 0, 0, 0,
         A2F_TRIG_WINDOW, A2F_FLAG_IRQ, A2F_FLAG_IRQ, 6},
    };
    static const size_t capacities[] = {1u, 2u, 7u, 64u, 1728u};
    static syn_ev_t stream[1000];
    static a2f_event_t drain[1728];
    static uint8_t wire_tap[A2F_HEADER_SIZE + 1728u * A2F_RECORD_SIZE];
    static uint8_t wire_cap[A2F_HEADER_SIZE + 1728u * A2F_RECORD_SIZE];
    size_t c, k, i;

    printf("-- D: ring integrity + capture-model differential\n");
    for (c = 0; c < sizeof(capacities) / sizeof(capacities[0]); c++) {
        for (k = 0; k < sizeof(configs) / sizeof(configs[0]); k++) {
            a2f_tap_t tap;
            a2f_capture_t cap;
            a2f_filter_t cf = {0};
            a2f_header_t ht, hc;
            size_t lt = 0, lc = 0;
            int wrap;

            cf.addr_filter_en = configs[k].addr_filter_en;
            cf.addr_lo = configs[k].addr_lo;
            cf.addr_hi = configs[k].addr_hi;
            cf.required_mask = configs[k].required_mask;
            cf.required_value = configs[k].required_value;
            cf.trigger_mode = configs[k].trigger_mode;
            cf.trigger_mask = configs[k].trigger_mask;
            cf.trigger_value = configs[k].trigger_value;
            cf.window_events = configs[k].window_events;

            for (wrap = 0; wrap < 2; wrap++) {
                a2f_tap_record_t ring[1728];
                a2f_event_t cring[1728];
                make_stream(stream, 1000u, wrap);
                CHECK(a2f_tap_init(&tap, ring, capacities[c], &configs[k]) == 0,
                      "d tap init");
                CHECK(a2f_capture_init(&cap, cring, capacities[c], &cf) == 0,
                      "d cap init");
                for (i = 0; i < 1000u; i++) {
                    a2f_tap_pins_t pins;
                    memset(&pins, 0, sizeof(pins));
                    pins.addr = stream[i].addr;
                    pins.data = stream[i].data;
                    pins.rw_pin = (stream[i].flags & A2F_FLAG_WRITE)
                                      ? A2F_RW_PIN_WRITE
                                      : A2F_RW_PIN_READ;
                    pins.ioselect =
                        (uint8_t)((stream[i].flags & A2F_FLAG_IOSEL) ? 1 : 0);
                    pins.devsel =
                        (uint8_t)((stream[i].flags & A2F_FLAG_DEVSEL) ? 1 : 0);
                    pins.irq =
                        (uint8_t)((stream[i].flags & A2F_FLAG_IRQ) ? 1 : 0);
                    (void)a2f_tap_sample(&tap, stream[i].cycle, &pins, 0u);
                    (void)a2f_capture_push(&cap, stream[i].cycle,
                                           stream[i].addr, stream[i].data,
                                           stream[i].flags);
                }
                CHECK(a2f_tap_count(&tap) == a2f_capture_count(&cap),
                      "d count parity");
                CHECK(tap.overflow_count == cap.dropped, "d dropped parity");
                CHECK(tap.captured == cap.captured, "d captured parity");
                CHECK(tap.filtered_out == cap.filtered_out, "d filtered parity");
                CHECK(tap.trigger_hits == cap.trigger_hits,
                      "d trigger parity");
                CHECK(a2f_tap_drain(&tap, drain, 1728u) ==
                          (long)a2f_tap_count(&tap),
                      "d drain");
                for (i = 0; i < a2f_tap_count(&tap); i++) {
                    a2f_event_t ce;
                    CHECK(a2f_capture_get(&cap, i, &ce) == 0, "d cap get");
                    CHECK(drain[i].delta_cycles == ce.delta_cycles &&
                              drain[i].address == ce.address &&
                              drain[i].data == ce.data &&
                              drain[i].flags == ce.flags,
                          "d record parity");
                }
                CHECK(a2f_tap_serialize(&tap, wire_tap, sizeof(wire_tap),
                                        &lt) == 0,
                      "d tap serialize");
                CHECK(a2f_capture_serialize(&cap, wire_cap, sizeof(wire_cap),
                                            &lc) == 0,
                      "d cap serialize");
                CHECK(lt == lc, "d wire length parity");
                CHECK(memcmp(wire_tap, wire_cap, lt) == 0,
                      "d wire bytes identical");
                a2f_tap_header(&tap, &ht);
                a2f_capture_header(&cap, &hc);
                CHECK(ht.recorded == hc.recorded && ht.dropped == hc.dropped &&
                          ht.total_cycles == hc.total_cycles &&
                          ht.trigger_hits == hc.trigger_hits,
                      "d header parity");
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* E. retained a2trace_v1 corpus replay                                */
/* ------------------------------------------------------------------ */

static long read_file(const char *path, uint8_t *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    long n;
    if (f == NULL) {
        return -1;
    }
    n = (long)fread(buf, 1u, cap, f);
    fclose(f);
    return n;
}

static void section_e_file(const char *path)
{
    static uint8_t buf[1u << 20];
    static a2f_event_t events[8192];
    static uint8_t out[A2F_HEADER_SIZE + 8192u * A2F_RECORD_SIZE];
    a2f_header_t hdr;
    a2f_replay_stats_t stats;
    a2f_tap_record_t ring[8192];
    a2f_tap_t tap;
    a2f_tap_filter_t filter = {0};
    long len;
    uint32_t cycle = 0;
    size_t i, out_len = 0;
    char msg[160];

    len = read_file(path, buf, sizeof(buf));
    snprintf(msg, sizeof(msg), "corpus %s: readable", path);
    CHECK(len > 0, msg);
    if (len <= 0) {
        return;
    }
    CHECK(a2f_replay_header(buf, (size_t)len, &hdr) == 0, "corpus header");
    CHECK(a2f_replay_decode(buf, (size_t)len, events, 8192u, &stats) == 0,
          "corpus decode");
    CHECK(hdr.capacity_records <= 8192u && hdr.capacity_records > 0u &&
              hdr.recorded <= 8192u,
          "corpus fits the model ring");
    if (hdr.capacity_records > 8192u || hdr.capacity_records == 0u ||
        hdr.recorded > 8192u) {
        return;
    }
    CHECK(a2f_tap_init(&tap, ring, (size_t)hdr.capacity_records, &filter) == 0,
          "corpus tap init");
    a2f_tap_set_oracle_sync(&tap, 1);
    for (i = 0; i < (size_t)hdr.recorded; i++) {
        a2f_tap_pins_t pins;
        uint8_t oracle = 0;
        memset(&pins, 0, sizeof(pins));
        cycle += events[i].delta_cycles;
        pins.addr = events[i].address;
        pins.data = events[i].data;
        pins.rw_pin = a2f_flags_to_rw_pin(events[i].flags);
        pins.ioselect =
            (uint8_t)((events[i].flags & A2F_FLAG_IOSEL) ? 1u : 0u);
        pins.devsel =
            (uint8_t)((events[i].flags & A2F_FLAG_DEVSEL) ? 1u : 0u);
        pins.irq = (uint8_t)((events[i].flags & A2F_FLAG_IRQ) ? 1u : 0u);
        pins.res = (uint8_t)((events[i].flags & A2F_FLAG_RESET) ? 1u : 0u);
        oracle = (uint8_t)((events[i].flags & A2F_FLAG_SYNC) ? 1u : 0u);
        (void)a2f_tap_sample(&tap, cycle, &pins, oracle);
    }
    CHECK(a2f_tap_count(&tap) == (size_t)hdr.recorded,
          "corpus all records captured");
    CHECK(a2f_tap_overflow_count(&tap) == 0u, "corpus no overflow");
    CHECK(a2f_tap_serialize(&tap, out, sizeof(out), &out_len) == 0,
          "corpus serialize");
    snprintf(msg, sizeof(msg), "corpus %s: byte-identical re-encode", path);
    CHECK(out_len == (size_t)len && memcmp(out, buf, (size_t)len) == 0, msg);
}

/* ------------------------------------------------------------------ */
/* F. deterministic golden vectors                                     */
/* ------------------------------------------------------------------ */

static int emit_vectors(const char *path)
{
    static const a2f_tap_filter_t vf = {
        1, 0x0300, 0x03FF, A2F_TAP_RW_WRITE_ONLY, A2F_TAP_SLOT_OFF, 0, 0, 0,
        A2F_TRIG_WINDOW, A2F_FLAG_IOSEL, A2F_FLAG_IOSEL, 3};
    a2f_tap_t tap;
    a2f_header_t hdr;
    FILE *f = fopen(path, "w");
    size_t i;

    if (f == NULL) {
        return -1;
    }
    fprintf(f, "A2FPGA_PASSIVE_TAP_VECTORS 1\n");
    fprintf(f, "CONFIG cap=8 addr_en=1 lo=0300 hi=03FF rw=2 slot_mode=0 "
               "slot=FF req_mask=00 req_val=00 trig_mode=2 trig_mask=10 "
               "trig_val=10 window=3\n");
    /* 40 mixed samples: addr range + write-only + IOSEL trigger window,
     * so the vectors cover the filter datapath and the ring overwrite. */
    CHECK(a2f_tap_init(&tap, g_ring, 8u, &vf) == 0, "vector tap init");
    for (i = 0; i < 40u; i++) {
        a2f_tap_pins_t pins;
        int r;
        uint8_t rw = (uint8_t)((i % 3u) == 0u ? A2F_RW_PIN_WRITE
                                              : A2F_RW_PIN_READ);
        memset(&pins, 0, sizeof(pins));
        pins.addr = (uint16_t)(0x0300u + (i % 40u));
        pins.data = (uint8_t)(0xA0u + i);
        pins.rw_pin = rw;
        pins.ioselect = (uint8_t)((i % 5u) == 0u ? 1u : 0u);
        pins.devsel = (uint8_t)((i % 7u) == 0u ? 1u : 0u);
        pins.irq = (uint8_t)((i % 11u) == 0u ? 1u : 0u);
        r = a2f_tap_sample(&tap, (uint32_t)(i * 2u), &pins, 0u);
        fprintf(f, "S cycle=%08x addr=%04x data=%02x rw=%u io=%u dev=%u "
                   "irq=%u res=%u oracle=0 -> %d\n",
                (unsigned)(i * 2u), (unsigned)pins.addr,
                (unsigned)pins.data, (unsigned)rw, (unsigned)pins.ioselect,
                (unsigned)pins.devsel, (unsigned)pins.irq,
                (unsigned)pins.res, r);
    }
    for (i = 0; i < a2f_tap_count(&tap); i++) {
        a2f_tap_record_t rec;
        (void)a2f_tap_get(&tap, i, &rec);
        fprintf(f, "REC %u cycle=%08x addr=%04x data=%02x flags=%02x\n",
                (unsigned)i, (unsigned)rec.cycle, (unsigned)rec.address,
                (unsigned)rec.data, (unsigned)rec.flags);
    }
    a2f_tap_header(&tap, &hdr);
    fprintf(f, "EXPECT seen=%llu captured=%llu filtered=%llu trig=%llu "
               "ovf=%llu sticky=%d count=%u\n",
            (unsigned long long)tap.seen, (unsigned long long)tap.captured,
            (unsigned long long)tap.filtered_out,
            (unsigned long long)tap.trigger_hits,
            (unsigned long long)tap.overflow_count, tap.overflow_sticky,
            (unsigned)hdr.recorded);
    fclose(f);
    return 0;
}

static int check_vectors(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[256];
    a2f_tap_t tap;
    a2f_tap_filter_t vf = {
        1, 0x0300, 0x03FF, A2F_TAP_RW_WRITE_ONLY, A2F_TAP_SLOT_OFF, 0, 0, 0,
        A2F_TRIG_WINDOW, A2F_FLAG_IOSEL, A2F_FLAG_IOSEL, 3};
    int in_scenario = 0;
    int bad = 0;

    if (f == NULL) {
        return -1;
    }
    if (fgets(line, sizeof(line), f) == NULL ||
        strncmp(line, "A2FPGA_PASSIVE_TAP_VECTORS 1", 28) != 0) {
        fclose(f);
        return -2;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        if (strncmp(line, "CONFIG ", 7) == 0) {
            CHECK(a2f_tap_init(&tap, g_ring, 8u, &vf) == 0, "vec tap init");
            in_scenario = 1;
        } else if (strncmp(line, "S ", 2) == 0 && in_scenario) {
            unsigned cycle, addr, data, rw, io, dev, irq, res, oracle;
            int expected;
            a2f_tap_pins_t pins;
            int r;
            if (sscanf(line,
                       "S cycle=%x addr=%x data=%x rw=%u io=%u dev=%u irq=%u "
                       "res=%u oracle=%u -> %d",
                       &cycle, &addr, &data, &rw, &io, &dev, &irq, &res,
                       &oracle, &expected) != 10) {
                bad++;
                continue;
            }
            memset(&pins, 0, sizeof(pins));
            pins.addr = (uint16_t)addr;
            pins.data = (uint8_t)data;
            pins.rw_pin = (uint8_t)rw;
            pins.ioselect = (uint8_t)io;
            pins.devsel = (uint8_t)dev;
            pins.irq = (uint8_t)irq;
            pins.res = (uint8_t)res;
            r = a2f_tap_sample(&tap, cycle, &pins, (uint8_t)oracle);
            CHECK(r == expected, "vector sample result");
        } else if (strncmp(line, "REC ", 4) == 0 && in_scenario) {
            unsigned idx, cycle, addr, data, flags;
            a2f_tap_record_t rec;
            if (sscanf(line, "REC %u cycle=%x addr=%x data=%x flags=%x", &idx,
                       &cycle, &addr, &data, &flags) != 5) {
                bad++;
                continue;
            }
            CHECK(a2f_tap_get(&tap, idx, &rec) == 0, "vector rec get");
            CHECK(rec.cycle == cycle && rec.address == (uint16_t)addr &&
                      rec.data == (uint8_t)data &&
                      rec.flags == (uint8_t)flags,
                  "vector rec");
        } else if (strncmp(line, "EXPECT ", 7) == 0 && in_scenario) {
            unsigned long long seen, captured, filtered, trig, ovf;
            unsigned count;
            int sticky;
            if (sscanf(line,
                       "EXPECT seen=%llu captured=%llu filtered=%llu "
                       "trig=%llu ovf=%llu sticky=%d count=%u",
                       &seen, &captured, &filtered, &trig, &ovf, &sticky,
                       &count) != 7) {
                bad++;
                continue;
            }
            CHECK(tap.seen == seen && tap.captured == captured &&
                      tap.filtered_out == filtered &&
                      tap.trigger_hits == trig &&
                      tap.overflow_count == ovf &&
                      tap.overflow_sticky == sticky &&
                      a2f_tap_count(&tap) == count,
                  "vector expect");
            in_scenario = 0;
        }
    }
    fclose(f);
    CHECK(bad == 0, "vector file parsed");
    return 0;
}

/* ------------------------------------------------------------------ */
/* CLI helpers: a2emu65 cross-check artifacts                          */
/* ------------------------------------------------------------------ */

static int dump_program2(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return -1;
    }
    /* prologue + body, exactly what the fixture loads at $0300 */
    {
        uint8_t img[VR6502_FIXTURE_PROLOGUE_LEN + sizeof(g_prog2)];
        memcpy(img, vr6502_fixture_prologue, VR6502_FIXTURE_PROLOGUE_LEN);
        memcpy(img + VR6502_FIXTURE_PROLOGUE_LEN, g_prog2, sizeof(g_prog2));
        if (fwrite(img, 1u, sizeof(img), f) != sizeof(img)) {
            fclose(f);
            return -1;
        }
    }
    fclose(f);
    return 0;
}

static int emit_fetches(const char *path)
{
    FILE *f = fopen(path, "w");
    uint32_t i;
    size_t k;

    if (f == NULL) {
        return -1;
    }
    fixture_init(g_prog2, sizeof(g_prog2));
    for (i = 0; i < 200u; i++) {
        g_cycle = i;
        vrEmu6502Tick(g_cpu);
        /* Stop once the JMP $0780 opcode has been fetched. */
        if (g_fetch_len > 0u && g_fetch_addrs[g_fetch_len - 1u] == 0x0311u) {
            break;
        }
    }
    for (k = 0; k < g_fetch_len; k++) {
        fprintf(f, "%04x\n", (unsigned)g_fetch_addrs[k]);
    }
    vrEmu6502Destroy(g_cpu);
    g_cpu = NULL;
    fclose(f);
    return 0;
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    int i;

    printf("test_a2fpga_passive_tap: A2-1862 HOST cross-validation\n");
    CHECK(a2f_device_headroom_check() == 1, "device headroom arithmetic");
    CHECK(A2F_DEVICE_BASELINE_VERIFIED == 1, "baseline verified flag");
    CHECK(A2F_TAP_RING_RECORDS_MAX == 1728u, "ring max from free BSRAM");
    CHECK(A2F_BUDGET_RING_RECORDS > A2F_TAP_RING_RECORDS_MAX,
          "v0.1 64 KiB ring does not fit measured free BSRAM");

    section_a();
    section_b();
    section_c();
    section_d();

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--corpus") == 0 && i + 1 < argc) {
            section_e_file(argv[++i]);
        } else if (strcmp(argv[i], "--emit-vectors") == 0 && i + 1 < argc) {
            CHECK(emit_vectors(argv[++i]) == 0, "emit vectors");
        } else if (strcmp(argv[i], "--check-vectors") == 0 && i + 1 < argc) {
            CHECK(check_vectors(argv[++i]) == 0, "check vectors");
        } else if (strcmp(argv[i], "--dump-program2") == 0 && i + 1 < argc) {
            CHECK(dump_program2(argv[++i]) == 0, "dump program2");
        } else if (strcmp(argv[i], "--emit-fetches") == 0 && i + 1 < argc) {
            CHECK(emit_fetches(argv[++i]) == 0, "emit fetches");
        } else {
            printf("unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

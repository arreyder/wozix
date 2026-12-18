/*
 * HOST differential replay-oracle + 65C02 bus-capture bridge test.
 *
 * Runs a real hand-assembled 65C02 program on the vendored
 * cycle-stepped vrEmu6502 core (the same core tools/a2emu65 uses),
 * taps every bus cycle into the A2FPGA capture ring, and proves against
 * an independent reference recording of the same bus cycles:
 *
 *   1. capture -> serialize -> decode roundtrip is byte-identical and
 *      the replay oracle's summary equals a reference accumulator;
 *   2. filter / trigger invariants hold for a matrix of configurations;
 *   3. ring wraparound keeps the surviving tail and its deltas;
 *   4. decode -> canonical re-encode and decode -> absolute-cycle replay
 *      are byte-identical (the CLI `import` contract).
 *
 * The tap's SYNC classification uses vrEmu6502GetOpcodeCycle()==0 with
 * the current opcode address; the fixture program's fetch sequence is
 * asserted against the hand-assembled listing so the classification
 * cannot silently drift.
 */
#define VR_EMU_6502_STATIC
#include "vrEmu6502.h"

#include <stdio.h>
#include <string.h>

#include "a2fpga_capture.h"
#include "a2fpga_replay.h"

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

/* ------------------------------------------------------------------ */
/* Fixture state                                                        */
/* ------------------------------------------------------------------ */

static uint8_t g_mem[65536];
static uint32_t g_cycle;
static VrEmu6502 *g_cpu;
static int g_irq_arm;        /* set when the CLI opcode is fetched */
static int g_irq_raised;
static int g_rti_seen;
static uint32_t g_rti_cycle;
static unsigned g_fetches;

static a2f_event_t g_ref[A2F_BUDGET_RING_RECORDS];
static uint32_t g_ref_abs[A2F_BUDGET_RING_RECORDS];
static size_t g_ref_len;
static uint32_t g_ref_last_cycle;
static int g_ref_have_last;

static a2f_event_t g_ring[A2F_BUDGET_RING_RECORDS];
static a2f_event_t g_events[A2F_BUDGET_RING_RECORDS];
static a2f_capture_t g_cap;

/* Hand-assembled program (see comments); runs until the RTI trace. */
/* The prologue initializes P and SP explicitly: vrEmu6502New() leaves
 * flags/SP untouched (Reset only edits them), so a fixture that never
 * ran SEI/CLD/CLC/LDX/TXS is not reproducible across CPU instances. */
static const uint8_t g_prog[] = {
    0x78,             /* $0300 SEI          */
    0xD8,             /* $0301 CLD          */
    0x18,             /* $0302 CLC          */
    0xA2, 0xFD,       /* $0303 LDX #$FD     */
    0x9A,             /* $0305 TXS          */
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

static void tap(uint16_t addr, uint8_t data, int is_write)
{
    uint8_t flags = 0;
    int is_fetch = 0;

    if (g_cpu == NULL) {
        return; /* vrEmu6502New() reads the reset vector pre-assignment */
    }
    if (is_write) {
        flags |= A2F_FLAG_WRITE;
    } else if (vrEmu6502GetOpcodeCycle(g_cpu) == 0 &&
               addr == vrEmu6502GetCurrentOpcodeAddr(g_cpu)) {
        is_fetch = 1;
        flags |= A2F_FLAG_SYNC;
    }
    if (addr >= 0xC000u && addr <= 0xCFFFu) {
        flags |= A2F_FLAG_IOSEL;
    }
    if (addr >= 0xC400u && addr <= 0xC4FFu) {
        flags |= A2F_FLAG_DEVSEL;
    }
    if (*vrEmu6502Int(g_cpu) == IntRequested) {
        flags |= A2F_FLAG_IRQ;
    }

    /* Independent reference recording (no library calls). */
    if (g_ref_len < A2F_BUDGET_RING_RECORDS) {
        a2f_event_t ev;
        ev.delta_cycles = g_ref_have_last ? (g_cycle - g_ref_last_cycle) : 0u;
        ev.address = addr;
        ev.data = data;
        ev.flags = flags;
        g_ref[g_ref_len] = ev;
        g_ref_abs[g_ref_len] = g_cycle;
        g_ref_len++;
        g_ref_last_cycle = g_cycle;
        g_ref_have_last = 1;
    }
    (void)a2f_capture_push(&g_cap, g_cycle, addr, data, flags);

    if (is_fetch) {
        g_fetches++;
        if (data == 0x58u) {
            g_irq_arm = 1; /* raise IRQ once CLI has fetched */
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
        v = 0x5Au; /* virtual Mockingboard data port */
        if (!isDbg && g_cpu != NULL &&
            *vrEmu6502Int(g_cpu) == IntRequested) {
            *vrEmu6502Int(g_cpu) = IntCleared; /* device ack */
        }
    } else if ((addr & 0xFF00u) == 0xC000u) {
        v = (addr == 0xC000u) ? 0xB3u : 0x00u; /* keyboard data / switches */
    } else {
        v = g_mem[addr];
    }
    if (!isDbg) {
        tap(addr, v, 0);
    }
    return v;
}

static void bus_write(uint16_t addr, uint8_t val)
{
    if ((addr & 0xF000u) != 0xC000u) {
        g_mem[addr] = val;
    }
    tap(addr, val, 1);
}

static void fixture_init(void)
{
    static const uint8_t reset_lo = 0x00, reset_hi = 0x04;

    memset(g_mem, 0, sizeof(g_mem));
    memcpy(g_mem + 0x0300, g_prog, sizeof(g_prog));
    memcpy(g_mem + 0x0400, g_handler, sizeof(g_handler));
    g_mem[0xFFFE] = reset_lo;
    g_mem[0xFFFF] = reset_hi;

    g_cycle = 0;
    g_irq_arm = 0;
    g_irq_raised = 0;
    g_rti_seen = 0;
    g_rti_cycle = 0;
    g_fetches = 0;
    g_ref_len = 0;
    g_ref_last_cycle = 0;
    g_ref_have_last = 0;

    g_cpu = vrEmu6502New(CPU_W65C02, bus_read, bus_write);
    vrEmu6502SetPC(g_cpu, 0x0300);
}

#define FIXTURE_MAX_TICKS 4000u
#define FIXTURE_RTI_SLACK 24u

/* Run the program to one RTI plus a small drain window. Deterministic. */
static void fixture_run(const a2f_filter_t *filter, size_t capacity)
{
    uint32_t i;

    fixture_init();
    CHECK(a2f_capture_init(&g_cap, g_ring, capacity, filter) == 0,
          "capture init");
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
/* Independent reference model                                          */
/* ------------------------------------------------------------------ */

static int ref_filter_passes(const a2f_filter_t *f, uint16_t addr,
                             uint8_t flags)
{
    if (f->addr_filter_en && (addr < f->addr_lo || addr > f->addr_hi)) {
        return 0;
    }
    if (f->io_mode == A2F_IO_ONLY_C0XX && (addr & 0xFF00u) != 0xC000u) {
        return 0;
    }
    if (f->io_mode == A2F_IO_EXCLUDE_C0XX && (addr & 0xFF00u) == 0xC000u) {
        return 0;
    }
    if ((flags & f->required_mask) != (f->required_value & f->required_mask)) {
        return 0;
    }
    return 1;
}

typedef struct {
    a2f_event_t ev[A2F_BUDGET_RING_RECORDS];
    size_t count;
    uint64_t seen, filtered_out, dropped, captured, trigger_hits;
} ref_capture_t;

static void ref_capture(const a2f_filter_t *f, size_t capacity,
                        ref_capture_t *out)
{
    uint64_t last_cycle = 0;
    int have_last = 0;
    uint32_t window = 0;
    size_t i;

    memset(&out->seen, 0, sizeof(out->seen));
    out->count = 0;
    out->filtered_out = 0;
    out->dropped = 0;
    out->captured = 0;
    out->trigger_hits = 0;

    for (i = 0; i < g_ref_len; i++) {
        const a2f_event_t *r = &g_ref[i];
        int is_trigger;
        a2f_event_t ev;

        out->seen++;
        if (!ref_filter_passes(f, r->address, r->flags)) {
            out->filtered_out++;
            continue;
        }
        is_trigger = (f->trigger_mask != 0u) &&
                     ((r->flags & f->trigger_mask) ==
                      (f->trigger_value & f->trigger_mask));
        if (is_trigger) {
            out->trigger_hits++;
        }
        if (f->trigger_mode == A2F_TRIG_ONLY && !is_trigger) {
            out->filtered_out++;
            continue;
        }
        if (f->trigger_mode == A2F_TRIG_WINDOW) {
            if (is_trigger) {
                window = f->window_events;
            }
            if (window == 0u) {
                out->filtered_out++;
                continue;
            }
            window--;
        }

        ev.delta_cycles = have_last ? (g_ref_abs[i] - (uint32_t)last_cycle)
                                    : 0u;
        ev.address = r->address;
        ev.data = r->data;
        ev.flags = r->flags;
        last_cycle = g_ref_abs[i];
        have_last = 1;
        if (out->count < capacity) {
            out->ev[out->count++] = ev;
        } else {
            memmove(&out->ev[0], &out->ev[1],
                    (capacity - 1u) * sizeof(a2f_event_t));
            out->ev[capacity - 1u] = ev;
            out->dropped++;
        }
        out->captured++;
    }
}

/* Reference summary oracle over the raw bus stream. */
static void ref_accumulate(a2f_replay_stats_t *st, const a2f_event_t *ev,
                           size_t n)
{
    uint64_t total = 0;
    size_t i;

    for (i = 0; i < n; i++) {
        const a2f_event_t *e = &ev[i];
        total += e->delta_cycles;
        st->records++;
        if (e->flags & A2F_FLAG_MARKER) {
            st->marker_records++;
            if (e->data == A2F_MARKER_OVERFLOW) {
                st->overflow_markers++;
            }
            continue;
        }
        if (e->flags & A2F_FLAG_SYNC) {
            st->opcode_fetches++;
        }
        if (e->flags & A2F_FLAG_WRITE) {
            st->write_count++;
        } else {
            st->read_count++;
        }
        if ((e->address & 0xFF00u) == 0xC000u) {
            st->c0xx_total++;
            st->c0xx_hist[(e->address >> 4) & 0xFu]++;
            if (e->address < 0xC080u) {
                st->softswitch_count++;
                if (st->have_last_softswitch &&
                    st->last_softswitch_addr != e->address) {
                    st->softswitch_transitions++;
                }
                st->last_softswitch_addr = e->address;
                st->have_last_softswitch = 1;
            } else {
                st->slot_io_count++;
            }
        }
        if (e->flags & A2F_FLAG_IRQ) {
            if (st->irq_events > 0) {
                uint64_t gap = total - st->last_irq_cycle;
                if (gap > st->max_irq_gap_cycles) {
                    st->max_irq_gap_cycles = gap;
                }
            }
            if (!st->irq_pending) {
                st->irq_pending = 1;
                st->irq_first_cycle = total;
            }
            st->last_irq_cycle = total;
            st->irq_events++;
        }
        if ((e->flags & A2F_FLAG_SYNC) && e->data == 0x40u) {
            st->rti_fetches++;
            if (st->irq_pending) {
                uint64_t lat = total - st->irq_first_cycle;
                st->irq_rti_count++;
                st->irq_rti_sum_cycles += lat;
                if (st->irq_rti_count == 1u ||
                    lat < st->irq_rti_min_cycles) {
                    st->irq_rti_min_cycles = lat;
                }
                if (lat > st->irq_rti_max_cycles) {
                    st->irq_rti_max_cycles = lat;
                }
                if (!st->irq_to_rti_valid) {
                    st->irq_to_rti_valid = 1;
                    st->irq_to_rti_cycles = lat;
                }
                st->irq_pending = 0;
            }
        }
    }
    st->total_cycles = total;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static size_t build_capture(uint8_t *buf, size_t buf_cap,
                            const a2f_filter_t *filter, size_t capacity,
                            ref_capture_t *ref)
{
    static const a2f_filter_t none = {0};
    const a2f_filter_t *f = (filter != NULL) ? filter : &none;
    size_t len = 0;
    size_t i;

    fixture_run(f, capacity);
    ref_capture(f, capacity, ref);
    CHECK(a2f_capture_count(&g_cap) == ref->count, "capture count = reference");
    CHECK(g_cap.seen == ref->seen, "seen counter");
    CHECK(g_cap.filtered_out == ref->filtered_out, "filtered counter");
    CHECK(g_cap.captured == ref->captured, "captured counter");
    CHECK(g_cap.dropped == ref->dropped, "dropped counter");
    CHECK(g_cap.trigger_hits == ref->trigger_hits, "trigger counter");
    for (i = 0; i < ref->count; i++) {
        a2f_event_t ev;
        CHECK(a2f_capture_get(&g_cap, i, &ev) == 0, "get captured");
        CHECK(memcmp(&ev, &ref->ev[i], sizeof(ev)) == 0,
              "captured record identity");
    }
    CHECK(a2f_capture_serialize(&g_cap, buf, buf_cap, &len) == 0,
          "serialize capture");
    return len;
}

static void stats_equal(const a2f_replay_stats_t *a,
                        const a2f_replay_stats_t *b, const char *what)
{
    CHECK(memcmp(a, b, sizeof(*a)) == 0, what);
}

static void test_roundtrip_and_oracle(void)
{
    uint8_t buf[65584];
    size_t len;
    ref_capture_t ref;
    a2f_header_t hdr;
    a2f_replay_stats_t decoded;
    a2f_replay_stats_t expected;
    a2f_check_result_t res;
    size_t i;

    len = build_capture(buf, sizeof(buf), NULL, A2F_BUDGET_RING_RECORDS, &ref);
    CHECK(g_ref_len > 0 && ref.count == g_ref_len, "full capture kept all");

    /* The first 12 opcode fetches must match the hand listing. */
    {
        static const uint8_t want[12] = {0x78, 0xD8, 0x18, 0xA2, 0x9A, 0xA9,
                                         0x8D, 0xA9, 0x8D, 0xA2, 0xBD, 0x9D};
        size_t j = 0, k;
        for (k = 0; k < g_ref_len && j < 12u; k++) {
            if ((g_ref[k].flags & A2F_FLAG_SYNC) != 0) {
                CHECK(g_ref[k].data == want[j], "fetch sequence opcode");
                j++;
            }
        }
        CHECK(j == 12u, "fetch sequence length");
    }
    /* Exactly one RTI fetch, at $0408, with data 0x40 (the drain
     * window after it contains further JMP fetches, so scan for it). */
    {
        size_t k;
        size_t rti_hits = 0u;
        for (k = 0u; k < g_ref_len; k++) {
            if ((g_ref[k].flags & A2F_FLAG_SYNC) != 0 &&
                g_ref[k].data == 0x40u) {
                rti_hits++;
                CHECK(g_ref[k].address == 0x0408u, "RTI fetch at $0408");
            }
        }
        CHECK(rti_hits == 1u, "exactly one RTI fetch");
        CHECK(g_rti_seen == 1, "fixture saw the RTI");
    }

    res = a2f_trace_check(buf, len, &hdr, &decoded);
    CHECK(res.code == A2F_CHECK_OK, "bridge capture passes strict check");
    CHECK(hdr.recorded == (uint64_t)g_ref_len, "header records");
    CHECK(hdr.capacity_records == A2F_BUDGET_RING_RECORDS, "header capacity");

    memset(&expected, 0, sizeof(expected));
    ref_accumulate(&expected, g_ref, g_ref_len);
    stats_equal(&expected, &decoded, "oracle summary = reference summary");
    CHECK(decoded.records == (uint64_t)g_ref_len, "records counted");
    CHECK(decoded.opcode_fetches == g_fetches, "fetch count = taps");
    CHECK(decoded.rti_fetches == 1, "one RTI fetch");
    CHECK(decoded.irq_events > 0 && decoded.irq_to_rti_valid == 1,
          "IRQ to RTI captured");
    CHECK(decoded.total_cycles == g_ref_abs[g_ref_len - 1],
          "cycle accounting equals last tap cycle");

    /* Byte-identical record-by-record decode against the reference. */
    {
        size_t count = (size_t)hdr.recorded;
        CHECK(a2f_replay_decode(buf, len, g_events, A2F_BUDGET_RING_RECORDS,
                                NULL) == 0,
              "decode");
        for (i = 0; i < count; i++) {
            CHECK(memcmp(&g_events[i], &g_ref[i], sizeof(a2f_event_t)) == 0,
                  "decoded record = reference record");
        }
    }

    /* Canonical re-encode (the CLI import contract). */
    {
        uint8_t enc[65584];
        size_t elen = 0;
        CHECK(a2f_trace_encode(&hdr, g_events, (size_t)hdr.recorded, enc,
                               sizeof(enc), &elen) == 0,
              "re-encode");
        CHECK(elen == len && memcmp(enc, buf, len) == 0,
              "re-encode byte-identical");
    }

    /* Absolute-cycle replay into a fresh ring is byte-identical. */
    {
        static const a2f_filter_t none = {0};
        a2f_event_t ring2[A2F_BUDGET_RING_RECORDS];
        a2f_capture_t cap2;
        uint8_t buf2[65584];
        size_t len2 = 0;
        uint32_t abs = 0;
        size_t count = (size_t)hdr.recorded;

        CHECK(a2f_capture_init(&cap2, ring2, A2F_BUDGET_RING_RECORDS, &none) ==
                  0,
              "replay ring init");
        for (i = 0; i < count; i++) {
            abs += g_events[i].delta_cycles;
            (void)a2f_capture_push(&cap2, abs, g_events[i].address,
                                   g_events[i].data, g_events[i].flags);
        }
        CHECK(a2f_capture_serialize(&cap2, buf2, sizeof(buf2), &len2) == 0,
              "replay serialize");
        CHECK(len2 == len && memcmp(buf2, buf, len) == 0,
              "replay roundtrip byte-identical");
    }
}

static void test_filter_matrix(void)
{
    static const a2f_filter_t none = {0};
    static const a2f_filter_t sync_only = {
        0, 0, 0, A2F_IO_ANY, A2F_FLAG_SYNC, A2F_FLAG_SYNC,
        A2F_TRIG_OFF, 0, 0, 0};
    static const a2f_filter_t c0xx_iosel = {
        1, 0xC000u, 0xC0FFu, A2F_IO_ONLY_C0XX, A2F_FLAG_IOSEL, A2F_FLAG_IOSEL,
        A2F_TRIG_OFF, 0, 0, 0};
    static const a2f_filter_t no_io = {
        0, 0, 0, A2F_IO_EXCLUDE_C0XX, 0, 0, A2F_TRIG_OFF, 0, 0, 0};
    static const a2f_filter_t trig_irq = {
        0, 0, 0, A2F_IO_ANY, 0, 0, A2F_TRIG_ONLY, A2F_FLAG_IRQ, A2F_FLAG_IRQ,
        0};
    static const a2f_filter_t win_irq = {
        0, 0, 0, A2F_IO_ANY, 0, 0, A2F_TRIG_WINDOW, A2F_FLAG_IRQ,
        A2F_FLAG_IRQ, 4};
    static const struct {
        const char *name;
        const a2f_filter_t *f;
        size_t capacity;
    } cases[] = {
        {"none", &none, A2F_BUDGET_RING_RECORDS},
        {"sync-only", &sync_only, A2F_BUDGET_RING_RECORDS},
        {"c0xx-iosel", &c0xx_iosel, A2F_BUDGET_RING_RECORDS},
        {"exclude-io", &no_io, A2F_BUDGET_RING_RECORDS},
        {"trigger-irq", &trig_irq, A2F_BUDGET_RING_RECORDS},
        {"window-irq-4", &win_irq, A2F_BUDGET_RING_RECORDS},
        {"none-wrap-32", &none, 32u},
        {"sync-wrap-16", &sync_only, 16u},
    };
    uint8_t buf[65584];
    size_t c;

    for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        ref_capture_t ref;
        size_t len = build_capture(buf, sizeof(buf), cases[c].f,
                                   cases[c].capacity, &ref);
        a2f_check_result_t res;
        CHECK(len > 0, "filter case serialized");
        res = a2f_trace_check(buf, len, NULL, NULL);
        CHECK(res.code == A2F_CHECK_OK, "filter case strict check");
        if (strcmp(cases[c].name, "trigger-irq") == 0) {
            size_t i;
            for (i = 0; i < ref.count; i++) {
                CHECK((ref.ev[i].flags & A2F_FLAG_IRQ) != 0,
                      "trigger-irq captured record has IRQ");
            }
            CHECK(ref.count > 0, "trigger-irq captured something");
        }
        if (strcmp(cases[c].name, "none-wrap-32") == 0) {
            CHECK(g_ref_len > 32u && g_cap.dropped == g_ref_len - 32u,
                  "wrap-32 drop accounting");
            CHECK(ref.count == 32u, "wrap-32 keeps capacity records");
        }
        if (strcmp(cases[c].name, "sync-wrap-16") == 0) {
            CHECK(g_cap.dropped == ref.captured - ref.count,
                  "sync-wrap-16 drop accounting");
        }
    }
}

int main(void)
{
    test_roundtrip_and_oracle();
    test_filter_matrix();

    printf("bridge: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}

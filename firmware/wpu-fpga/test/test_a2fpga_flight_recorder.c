/*
 * test_a2fpga_flight_recorder.c — HOST reference-model tests for the
 * GitHub #51 A2FPGA flight recorder / hardware profiler (A2-3799).
 *
 * Covers:
 *   - profile counters against a hand-counted event stream (bank changes,
 *     unknown banks, per-slot reads/writes, 4 KiB range hits, reset/sync
 *     separation, dropped/marker accounting);
 *   - bounded triggerable pre-event ring semantics (A2F_TRIG_PRE): rolling
 *     pre-history, first-trigger freeze, post-trigger window, ring
 *     overflow accounting, zero post window, no-trigger rolling;
 *   - CPU RES retention (recorded, never clears ring/counters/pre state);
 *   - live a2fr_recorder_sample() vs decoded-event a2fr_profile_event()
 *     parity, including the HOST-only oracle SYNC path.
 *
 * HOST/MODEL evidence only. The matching RTL is
 * rtl/a2fpga_flight_recorder.v, exercised by rtl/tb_a2fpga_flight_recorder.v.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_flight_recorder.h"
#include "a2fpga_passive_tap.h"
#include "a2fpga_trace.h"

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

static a2f_tap_pins_t make_pins(uint16_t addr, uint8_t data, int write)
{
    a2f_tap_pins_t p;
    memset(&p, 0, sizeof(p));
    p.addr = addr;
    p.data = data;
    p.rw_pin = write ? A2F_RW_PIN_WRITE : A2F_RW_PIN_READ;
    p.ioselect = (uint8_t)((addr >= 0xC000u && addr <= 0xCFFFu) ? 1u : 0u);
    p.devsel = (uint8_t)((addr >= 0xC4C0u && addr <= 0xC4CFu) ? 1u : 0u);
    return p;
}

/* ------------------------------------------------------------------ */
/* Profile counters from a hand-counted event stream                   */
/* ------------------------------------------------------------------ */

static void test_profile_counters(void)
{
    static const a2f_event_t events[] = {
        /* 0 */ {0, 0x0300u, 0x01u, A2F_FLAG_MARKER},
        /* 1 */ {1, 0x0100u, 0x00u, 0x00u},
        /* 2 */ {1, 0x0300u, 0xAAu, 0x00u},
        /* 3 */ {1, 0x0200u, 0x11u, A2F_FLAG_WRITE},
        /* 4 */ {1, 0xC073u, 0x03u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL},
        /* 5 */ {1, 0xC073u, 0x03u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL},
        /* 6 */ {1, 0xC073u, 0x05u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL},
        /* 7 */ {1, 0xC073u, 0x85u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL},
        /* 8 */ {1, 0x0400u, 0x00u, 0x00u},
        /* 9 */ {1, 0xC073u, 0x00u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL},
        /* 10 */ {1, 0xC0C1u, 0x00u, A2F_FLAG_IOSEL},
        /* 11 */ {1, 0xC0C2u, 0x22u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL},
        /* 12 */ {1, 0xC400u, 0x2Cu, A2F_FLAG_SYNC | A2F_FLAG_IOSEL},
        /* 13 */ {1, 0xC500u, 0x33u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL},
        /* 14 */ {1, 0xC083u, 0x00u, A2F_FLAG_IOSEL},
        /* 15 */ {1, 0xC083u, 0x44u, A2F_FLAG_WRITE | A2F_FLAG_IOSEL},
        /* 16 */ {1, 0xC7FFu, 0x55u, A2F_FLAG_IOSEL},
        /* 17 */ {1, 0xF123u, 0x66u, A2F_FLAG_RESET | A2F_FLAG_SYNC},
        /* 18 */ {1, 0xFFFCu, 0x00u, 0x00u},
        /* 19 */ {1, 0x0000u, A2F_MARKER_TRIGGER, A2F_FLAG_MARKER},
    };
    a2fr_profile_t p;
    size_t i;
    unsigned slot;

    printf("-- profile counters vs hand-counted stream\n");
    a2fr_profile_init(&p, 0, 0u);
    for (i = 0u; i < sizeof(events) / sizeof(events[0]); i++) {
        a2fr_profile_event(&p, &events[i]);
    }
    CHECK(p.samples == 20u, "samples includes markers");
    CHECK(p.bus_events == 18u, "bus events exclude markers");
    CHECK(p.marker_events == 2u, "marker events");
    CHECK(p.instruction_fetches == 2u, "sync fetch count");
    CHECK(p.reset_events == 1u, "reset events are recorded");
    CHECK(p.io_page_events == 12u, "C000-CFFF events");
    CHECK(p.bank_known == 1u && p.bank == 0u, "final bank known 0");
    CHECK(p.bank_changes == 3u, "bank changes unknown->3,3->5,unknown->0");
    CHECK(p.unknown_bank_writes == 1u, "invalid bit-7 C073 write");
    CHECK(p.unknown_bank_accesses == 3u,
          "unknown-bank accesses in 0200-BFFF only");
    CHECK(p.range_hits[0] == 4u, "range 0 hits");
    CHECK(p.range_hits[12] == 12u, "range C hits");
    CHECK(p.range_hits[15] == 2u, "range F hits");
    for (slot = 0u; slot < A2FR_SLOT_COUNT; slot++) {
        uint64_t er = 0u, ew = 0u;
        if (slot == 0u) { er = 1u; ew = 1u; }
        if (slot == 4u) { er = 2u; ew = 1u; }
        if (slot == 5u) { ew = 1u; }
        if (slot == 7u) { er = 1u; }
        CHECK(p.slot_reads[slot] == er, "slot read count");
        CHECK(p.slot_writes[slot] == ew, "slot write count");
    }

    /* A known initial bank suppresses early unknown-bank accounting and a
     * same-value write is not a bank change. */
    a2fr_profile_init(&p, 1, 7u);
    {
        a2f_event_t e;
        e.delta_cycles = 1u;
        e.address = 0x0300u;
        e.data = 0u;
        e.flags = 0u;
        a2fr_profile_event(&p, &e);
        CHECK(p.unknown_bank_accesses == 0u, "known initial bank");
        e.address = 0xC073u;
        e.data = 7u;
        e.flags = A2F_FLAG_WRITE;
        a2fr_profile_event(&p, &e);
        CHECK(p.bank_changes == 0u, "same-bank write is not a change");
        e.data = 8u;
        a2fr_profile_event(&p, &e);
        CHECK(p.bank_changes == 1u && p.bank == 8u, "bank change");
        e.data = 0x80u;
        a2fr_profile_event(&p, &e);
        CHECK(p.unknown_bank_writes == 1u && p.bank_known == 0u,
              "bit-7 write marks bank unknown");
        e.address = 0x0200u;
        e.flags = 0u;
        a2fr_profile_event(&p, &e);
        CHECK(p.unknown_bank_accesses == 1u,
              "unknown access after invalid write");
    }
}

/* ------------------------------------------------------------------ */
/* A2F_TRIG_PRE bounded pre-event ring                                 */
/* ------------------------------------------------------------------ */

static void test_pre_ring(void)
{
    static a2f_tap_record_t ring[8];
    a2fr_recorder_t r;
    a2f_tap_filter_t filt;
    a2f_tap_pins_t p;
    size_t i;
    static const uint16_t expect_addr[8] = {
        0x1007u, 0x1008u, 0x1009u, 0x100Au, 0x100Bu,
        0xC073u, 0x2000u, 0x2001u,
    };

    printf("-- A2F_TRIG_PRE pre-event ring / freeze / retention\n");
    memset(&filt, 0, sizeof(filt));
    filt.trigger_mode = A2F_TRIG_PRE;
    filt.trigger_mask = A2F_FLAG_IRQ;
    filt.trigger_value = A2F_FLAG_IRQ;
    filt.window_events = 2u;
    CHECK(a2fr_recorder_init(&r, ring, 8u, &filt, 1, 0u) == 0,
          "recorder init");
    a2f_tap_set_oracle_sync(&r.tap, 1);

    /* 12 pre-trigger samples: ring keeps the last 8, 4 overwritten.
     * Sample 0 also carries RES; it must not clear state. */
    for (i = 0u; i < 12u; i++) {
        p = make_pins((uint16_t)(0x1000u + i), (uint8_t)i, 0);
        p.res = (uint8_t)(i == 0u ? 1u : 0u);
        (void)a2fr_recorder_sample(&r, (uint32_t)i, &p, 0u);
    }
    CHECK(a2f_tap_count(&r.tap) == 8u, "ring full after pre-history");
    CHECK(r.tap.captured == 12u && r.tap.overflow_count == 4u,
          "pre-history overflow accounted");
    CHECK(r.tap.pre_triggered == 0 && r.tap.pre_frozen == 0,
          "no trigger yet");
    CHECK(r.profile.reset_events == 1u, "RES recorded before trigger");
    CHECK(a2f_tap_pre_triggered(&r.tap) == 0 &&
              a2f_tap_pre_frozen(&r.tap) == 0,
          "helpers report rolling");

    /* Trigger sample: RAMWorks $C073 write 3 plus IRQ. */
    p = make_pins(0xC073u, 0x03u, 1);
    p.irq = 1u;
    (void)a2fr_recorder_sample(&r, 100u, &p, 0u);
    CHECK(r.tap.pre_triggered == 1 && r.tap.pre_frozen == 0,
          "trigger captured, post window open");
    CHECK(r.tap.post_remaining == 2u, "two post-trigger events queued");

    /* Two post-trigger events close the window. */
    p = make_pins(0x2000u, 0xA1u, 0);
    (void)a2fr_recorder_sample(&r, 110u, &p, 0u);
    CHECK(r.tap.pre_frozen == 0 && r.tap.post_remaining == 1u,
          "first post event captured");
    p = make_pins(0x2001u, 0xA2u, 0);
    (void)a2fr_recorder_sample(&r, 120u, &p, 0u);
    CHECK(r.tap.pre_frozen == 1 && r.tap.post_remaining == 0u,
          "second post event freezes ring");

    /* Frozen: later samples (including another IRQ and a RES) are
     * rejected for the ring, still counted by the profile and
     * trigger_hits, and never clear the frozen state. */
    p = make_pins(0x2002u, 0xA3u, 0);
    p.irq = 1u;
    p.res = 1u;
    (void)a2fr_recorder_sample(&r, 130u, &p, 0u);
    p = make_pins(0x2003u, 0xA4u, 0);
    (void)a2fr_recorder_sample(&r, 140u, &p, 0u);
    CHECK(a2f_tap_count(&r.tap) == 8u, "ring bounded after freeze");
    CHECK(r.tap.captured == 15u, "captured trigger + 2 post only");
    CHECK(r.tap.overflow_count == 7u, "seven pre/post overwrites");
    CHECK(r.tap.seen == 17u && r.tap.filtered_out == 2u,
          "frozen samples filtered");
    CHECK(r.tap.trigger_hits == 2u, "trigger hits count all matches");
    CHECK(r.tap.pre_frozen == 1 && a2f_tap_pre_frozen(&r.tap) == 1,
          "frozen state retained across RES");
    CHECK(r.profile.samples == 17u && r.profile.bus_events == 17u,
          "profile sees all samples including frozen rejects");
    CHECK(r.profile.bank_changes == 1u && r.profile.bank == 3u,
          "profile bank change during trigger sample");
    CHECK(r.profile.reset_events == 2u,
          "CPU RES recorded, ring not cleared");
    CHECK(r.profile.range_hits[1] == 12u, "range 1 pre events");
    CHECK(r.profile.range_hits[2] == 4u, "range 2 post/frozen events");
    CHECK(r.profile.range_hits[12] == 1u, "range C trigger");
    CHECK(r.profile.io_page_events == 1u, "C073 trigger touches C000 page");

    /* Ring oldest-first exact survivor order; trigger record flags. */
    {
        static a2f_tap_record_t recs[8];
        static a2f_event_t drained[8];
        CHECK(a2f_tap_drain(&r.tap, drained, 7u) == -1,
              "drain rejects too-small event storage");
        CHECK(a2f_tap_drain(&r.tap, drained, 8u) == 8,
              "drain full ring");
        for (i = 0u; i < 8u; i++) {
            CHECK(a2f_tap_get(&r.tap, i, &recs[i]) == 0, "ring get");
            CHECK(recs[i].address == expect_addr[i],
                  "ring survivor order/address");
        }
        CHECK(recs[5].flags == (A2F_FLAG_WRITE | A2F_FLAG_IOSEL |
                                A2F_FLAG_IRQ),
              "trigger record flags");
        CHECK(recs[6].flags == 0u && recs[7].flags == 0u,
              "post records have physical flags only");
    }

    /* Zero post window: freeze on the trigger record itself. */
    {
        static a2f_tap_record_t zring[4];
        a2fr_recorder_t z;
        filt.window_events = 0u;
        CHECK(a2fr_recorder_init(&z, zring, 4u, &filt, 0, 0u) == 0,
              "zero-window init");
        for (i = 0u; i < 3u; i++) {
            p = make_pins((uint16_t)(0x0100u + i), (uint8_t)i, 0);
            (void)a2fr_recorder_sample(&z, (uint32_t)i, &p, 0u);
        }
        p = make_pins(0x0200u, 0x55u, 0);
        p.irq = 1u;
        (void)a2fr_recorder_sample(&z, 50u, &p, 0u);
        CHECK(z.tap.pre_triggered == 1 && z.tap.pre_frozen == 1,
              "window 0 freezes on trigger");
        CHECK(a2f_tap_count(&z.tap) == 4u, "trigger record included");
        {
            a2f_tap_record_t rec;
            CHECK(a2f_tap_get(&z.tap, 3u, &rec) == 0, "last record get");
            CHECK(rec.address == 0x0200u && rec.flags == A2F_FLAG_IRQ,
                  "last record is trigger");
        }
        p = make_pins(0x0300u, 0x66u, 0);
        (void)a2fr_recorder_sample(&z, 60u, &p, 0u);
        CHECK(z.tap.captured == 4u && z.tap.filtered_out == 1u,
              "post-trigger sample rejected with window 0");
        filt.window_events = 2u;
    }

    /* No trigger: PRE mode is a rolling ring forever. */
    {
        static a2f_tap_record_t nring[4];
        a2fr_recorder_t nr;
        CHECK(a2fr_recorder_init(&nr, nring, 4u, &filt, 0, 0u) == 0,
              "no-trigger init");
        for (i = 0u; i < 5u; i++) {
            p = make_pins((uint16_t)(0x0100u + i), (uint8_t)i, 0);
            (void)a2fr_recorder_sample(&nr, (uint32_t)i, &p, 0u);
        }
        CHECK(nr.tap.pre_triggered == 0 && nr.tap.pre_frozen == 0,
              "rolling without trigger");
        CHECK(a2f_tap_count(&nr.tap) == 4u &&
                  nr.tap.overflow_count == 1u,
              "rolling ring overflow");
    }
}

/* ------------------------------------------------------------------ */
/* Live sample profile vs decoded-event profile parity                 */
/* ------------------------------------------------------------------ */

static void test_live_event_parity(void)
{
    static a2f_tap_record_t ring[32];
    a2fr_recorder_t r;
    a2fr_profile_t ep;
    a2f_tap_filter_t filt;
    a2f_event_t evs[10];
    a2f_tap_pins_t p;
    size_t i;

    printf("-- live sample vs decoded-event profile parity\n");
    memset(&filt, 0, sizeof(filt));
    filt.trigger_mode = A2F_TRIG_OFF;
    CHECK(a2fr_recorder_init(&r, ring, 32u, &filt, 0, 0u) == 0,
          "parity recorder init");
    a2f_tap_set_oracle_sync(&r.tap, 1);
    memset(evs, 0, sizeof(evs));

    /* Mix RAMWorks bank transitions, slot windows, RES/IRQ and oracle
     * SYNC fetches; the flags array mirrors a2f_tap_pins_to_flags plus
     * the oracle SYNC bit. */
    for (i = 0u; i < 10u; i++) {
        uint16_t addr;
        uint8_t data = (uint8_t)(0x40u + i);
        int write = 0;
        uint8_t oracle = 0u;
        uint8_t flags;
        switch (i) {
        case 0u: addr = 0xC073u; data = 0x02u; write = 1; break;
        case 1u: addr = 0x0300u; break;
        case 2u: addr = 0xC0C0u; break;
        case 3u: addr = 0xC400u; oracle = 1u; break;
        case 4u: addr = 0xC4C1u; data = 0x99u; write = 1; break;
        case 5u: addr = 0xC073u; data = 0x82u; write = 1; break;
        case 6u: addr = 0x0400u; break;
        case 7u: addr = 0xF000u; oracle = 1u; break;
        case 8u: addr = 0xC073u; data = 0x01u; write = 1; break;
        default: addr = 0x0500u; break;
        }
        p = make_pins(addr, data, write);
        if (i == 7u) {
            p.res = 1u;
        }
        if (i == 2u) {
            p.irq = 1u;
        }
        (void)a2fr_recorder_sample(&r, (uint32_t)(i * 3u), &p, oracle);
        flags = a2f_tap_pins_to_flags(&p);
        if (oracle != 0u) {
            flags |= A2F_FLAG_SYNC;
        }
        evs[i].delta_cycles = 3u;
        evs[i].address = addr;
        evs[i].data = data;
        evs[i].flags = flags;
    }
    a2fr_profile_init(&ep, 0, 0u);
    for (i = 0u; i < 10u; i++) {
        a2fr_profile_event(&ep, &evs[i]);
    }
    CHECK(memcmp(&r.profile, &ep, sizeof(ep)) == 0,
          "live profile equals event replay profile");
    CHECK(r.profile.instruction_fetches == 2u,
          "oracle sync fetches counted in live path");
    CHECK(r.profile.bank_changes == 2u,
          "live path bank transitions (unknown->2, unknown->1)");
}

static void test_bad_args(void)
{
    static a2f_tap_record_t ring[4];
    a2fr_recorder_t r;
    a2fr_profile_t p;

    printf("-- bad args\n");
    CHECK(a2fr_recorder_init(NULL, ring, 4u, NULL, 0, 0u) == -1,
          "null recorder");
    CHECK(a2fr_recorder_init(&r, NULL, 4u, NULL, 0, 0u) == -1,
          "null ring");
    CHECK(a2fr_recorder_init(&r, ring, 0u, NULL, 0, 0u) == -1,
          "zero capacity");
    CHECK(a2fr_recorder_sample(NULL, 0u, NULL, 0u) == -1,
          "null sample args");
    a2fr_profile_init(NULL, 0, 0u);
    a2fr_profile_event(NULL, NULL);
    a2fr_profile_sample(NULL, 0u, 0u, 0u);
    (void)p;
    CHECK(1, "null profile calls tolerated");
}

int main(void)
{
    printf("test_a2fpga_flight_recorder: A2-3799 GitHub #51 HOST model\n");
    test_profile_counters();
    test_pre_ring();
    test_live_event_parity();
    test_bad_args();
    printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

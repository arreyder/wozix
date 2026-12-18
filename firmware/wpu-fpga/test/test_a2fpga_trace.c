/*
 * HOST unit + roundtrip tests for the A2FPGA passive bus-trace core.
 * Deterministic, no allocation-dependent behavior, exit != 0 on failure.
 */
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

static int event_eq(const a2f_event_t *a, const a2f_event_t *b)
{
    return a->delta_cycles == b->delta_cycles && a->address == b->address &&
           a->data == b->data && a->flags == b->flags;
}

static void test_budget_and_helpers(void)
{
    CHECK(a2f_budget_check() == 1, "fabric budget fits assumed device");
    CHECK(A2F_BUDGET_RING_BYTES == 65536u, "ring is 64 KiB BRAM");
    CHECK(a2f_addr_is_c0xx(0xC000u) == 1 && a2f_addr_is_c0xx(0xC0FFu) == 1,
          "$C0xx recognition");
    CHECK(a2f_addr_is_c0xx(0xC100u) == 0 && a2f_addr_is_c0xx(0xBFFFu) == 0,
          "non-$C0xx rejection");
    CHECK(a2f_flags_match(0x07u, 0x03u, 0x03u) == 1, "flag match hit");
    CHECK(a2f_flags_match(0x07u, 0x03u, 0x01u) == 0, "flag match miss");
}

static void test_ring_wrap_and_drops(void)
{
    a2f_event_t storage[4];
    a2f_capture_t cap;
    a2f_filter_t none;
    a2f_event_t ev;
    uint32_t i;
    memset(&none, 0, sizeof(none));

    CHECK(a2f_capture_init(NULL, storage, 4, &none) == -1, "init rejects NULL cap");
    CHECK(a2f_capture_init(&cap, NULL, 4, &none) == -1, "init rejects NULL storage");
    CHECK(a2f_capture_init(&cap, storage, 0, &none) == -1, "init rejects capacity 0");
    CHECK(a2f_capture_init(&cap, storage, 4, &none) == 0, "init ok");

    for (i = 0; i < 7u; i++) {
        CHECK(a2f_capture_push(&cap, 100u + i * 10u, (uint16_t)(0x2000u + i),
                               (uint8_t)i, A2F_FLAG_SYNC) == A2F_PUSH_CAPTURED,
              "unfiltered push captured");
    }
    CHECK(a2f_capture_count(&cap) == 4, "ring holds capacity records");
    CHECK(cap.dropped == 3, "3 oldest overwritten counted as dropped");
    CHECK(cap.captured == 7 && cap.seen == 7, "seen/captured counters");
    /* Oldest surviving is i==3 at 0x2003; its delta (10, from the overwritten
     * i==2 record) is preserved, so replay cycle sums stay exact. */
    CHECK(a2f_capture_get(&cap, 0, &ev) == 0 && ev.address == 0x2003u &&
              ev.delta_cycles == 10u,
          "oldest surviving record after wrap");
    CHECK(a2f_capture_get(&cap, 3, &ev) == 0 && ev.address == 0x2006u &&
              ev.delta_cycles == 10u,
          "newest record after wrap");
    CHECK(a2f_capture_get(&cap, 4, &ev) == -1, "get out of range rejected");
}

static void test_filter_and_trigger(void)
{
    a2f_event_t storage[16];
    a2f_capture_t cap;
    a2f_filter_t f;
    memset(&f, 0, sizeof(f));

    /* Address range + $C0xx-only + SYNC-required filter. */
    f.addr_filter_en = 1;
    f.addr_lo = 0xC000u;
    f.addr_hi = 0xC0FFu;
    f.io_mode = A2F_IO_ONLY_C0XX;
    f.required_mask = A2F_FLAG_SYNC;
    f.required_value = A2F_FLAG_SYNC;
    CHECK(a2f_capture_init(&cap, storage, 16, &f) == 0, "filtered init");
    CHECK(a2f_capture_push(&cap, 10, 0xC000, 0x10, A2F_FLAG_SYNC) == 1, "$C000 sync passes");
    CHECK(a2f_capture_push(&cap, 20, 0xC000, 0x10, A2F_FLAG_WRITE) == 0, "non-sync filtered");
    CHECK(a2f_capture_push(&cap, 30, 0x2000, 0xEA, A2F_FLAG_SYNC) == 0, "out-of-range filtered");
    CHECK(a2f_capture_push(&cap, 40, 0xC0FF, 0x20, A2F_FLAG_SYNC | A2F_FLAG_WRITE) == 1,
          "$C0FF sync passes");
    CHECK(cap.filtered_out == 2 && a2f_capture_count(&cap) == 2, "filter accounting");

    /* Delta is from previous *captured* cycle (40-10=30), not last seen. */
    {
        a2f_event_t ev;
        CHECK(a2f_capture_get(&cap, 1, &ev) == 0 && ev.delta_cycles == 30u,
              "delta spans filtered events");
    }

    /* Trigger-only on IRQ. */
    memset(&f, 0, sizeof(f));
    f.trigger_mode = A2F_TRIG_ONLY;
    f.trigger_mask = A2F_FLAG_IRQ;
    f.trigger_value = A2F_FLAG_IRQ;
    CHECK(a2f_capture_init(&cap, storage, 16, &f) == 0, "trigger-only init");
    CHECK(a2f_capture_push(&cap, 10, 0x2000, 0xEA, A2F_FLAG_SYNC) == 0, "no IRQ no capture");
    CHECK(a2f_capture_push(&cap, 20, 0x2000, 0xEA, A2F_FLAG_IRQ | A2F_FLAG_SYNC) == 1,
          "IRQ captures in trigger-only");
    CHECK(cap.trigger_hits == 1, "trigger hit counted");

    /* Trigger window of 2: trigger + next filter-passing event. */
    memset(&f, 0, sizeof(f));
    f.trigger_mode = A2F_TRIG_WINDOW;
    f.trigger_mask = A2F_FLAG_IRQ;
    f.trigger_value = A2F_FLAG_IRQ;
    f.window_events = 2;
    CHECK(a2f_capture_init(&cap, storage, 16, &f) == 0, "trigger-window init");
    CHECK(a2f_capture_push(&cap, 10, 0x2000, 0xEA, A2F_FLAG_SYNC) == 0, "pre-trigger filtered");
    CHECK(a2f_capture_push(&cap, 20, 0x2000, 0xEA, A2F_FLAG_IRQ) == 1, "trigger captured");
    CHECK(a2f_capture_push(&cap, 30, 0x2001, 0xEA, A2F_FLAG_SYNC) == 1, "window 2nd captured");
    CHECK(a2f_capture_push(&cap, 40, 0x2002, 0xEA, A2F_FLAG_SYNC) == 0, "window closed");
    CHECK(a2f_capture_count(&cap) == 2 && cap.trigger_hits == 1, "window accounting");
}

static void test_cycle_wrap_delta(void)
{
    a2f_event_t storage[4];
    a2f_capture_t cap;
    a2f_filter_t f;
    a2f_event_t ev;
    memset(&f, 0, sizeof(f));
    CHECK(a2f_capture_init(&cap, storage, 4, &f) == 0, "wrap init");
    (void)a2f_capture_push(&cap, 0xFFFFFFFEu, 0x2000, 0xEA, A2F_FLAG_SYNC);
    (void)a2f_capture_push(&cap, 0x00000002u, 0x2001, 0xEA, A2F_FLAG_SYNC);
    CHECK(a2f_capture_get(&cap, 1, &ev) == 0 && ev.delta_cycles == 4u,
          "32-bit cycle counter wrap delta");
}

static void build_sample(a2f_capture_t *cap, a2f_event_t *storage, size_t n)
{
    a2f_filter_t f;
    memset(&f, 0, sizeof(f));
    memset(storage, 0, n * sizeof(*storage));
    (void)a2f_capture_init(cap, storage, n, &f);
    /* opcode fetch, softswitch read, slot I/O write, IRQ window, RTI */
    (void)a2f_capture_push(cap, 100, 0x0200, 0xA9, A2F_FLAG_SYNC);
    (void)a2f_capture_push(cap, 102, 0xC061, 0x00, A2F_FLAG_IOSEL);            /* softswitch */
    (void)a2f_capture_push(cap, 104, 0xC090, 0x55, A2F_FLAG_WRITE | A2F_FLAG_IOSEL | A2F_FLAG_DEVSEL);
    (void)a2f_capture_push(cap, 110, 0x0300, 0xEA, A2F_FLAG_SYNC | A2F_FLAG_IRQ);
    (void)a2f_capture_push(cap, 118, 0x0301, 0xEA, A2F_FLAG_SYNC | A2F_FLAG_IRQ);
    (void)a2f_capture_push(cap, 130, 0xFFC0, 0x40, A2F_FLAG_SYNC);              /* RTI fetch */
}

static void test_roundtrip_and_stats(void)
{
    a2f_event_t storage[16];
    a2f_capture_t cap;
    uint8_t buf1[256];
    uint8_t buf2[256];
    size_t len1 = 0, len2 = 0;
    a2f_event_t decoded[16];
    a2f_replay_stats_t st;
    a2f_header_t hdr;
    size_t i;

    build_sample(&cap, storage, 16);
    CHECK(a2f_capture_serialize(&cap, buf1, sizeof(buf1), &len1) == 0, "serialize 1");
    CHECK(a2f_capture_serialize(&cap, buf2, sizeof(buf2), &len2) == 0, "serialize 2");
    CHECK(len1 == len2 && memcmp(buf1, buf2, len1) == 0,
          "encode deterministic (byte-identical x2)");

    CHECK(a2f_capture_serialize(&cap, buf1, 8, &len1) == -1 && len1 > 8,
          "short output buffer rejected with required length");

    CHECK(a2f_replay_header(buf1, len2, &hdr) == 0, "header parses");
    CHECK(hdr.recorded == 6 && hdr.dropped == 0, "header counters");

    memset(decoded, 0, sizeof(decoded));
    CHECK(a2f_replay_decode(buf1, len2, decoded, 16, &st) == 0, "decode ok");
    for (i = 0; i < 6; i++) {
        a2f_event_t orig;
        CHECK(a2f_capture_get(&cap, i, &orig) == 0, "get original");
        CHECK(event_eq(&orig, &decoded[i]), "roundtrip record identical");
    }
    CHECK(st.records == 6 && st.total_cycles == 30, "stats records/cycles");
    CHECK(st.opcode_fetches == 4, "opcode fetch count (SYNC)");
    CHECK(st.c0xx_total == 2 && st.softswitch_count == 1 && st.slot_io_count == 1,
          "$C0xx softswitch/slot split");
    CHECK(st.c0xx_hist[6] == 1 && st.c0xx_hist[9] == 1, "$C0xx histogram buckets");
    CHECK(st.write_count == 1 && st.read_count == 5, "read/write split");
    CHECK(st.softswitch_transitions == 0, "single softswitch = no transition");

    /* Chunked/streamed drain helpers match the serializer byte-for-byte. */
    {
        a2f_header_t chdr;
        uint8_t rec[A2F_RECORD_SIZE];
        a2f_event_t ev;
        CHECK(a2f_capture_serialize(&cap, buf1, sizeof(buf1), &len1) == 0,
              "serialize for header compare");
        a2f_capture_header(&cap, &chdr);
        CHECK(chdr.version == A2F_FORMAT_VERSION &&
                  chdr.capacity_records == 16u && chdr.total_cycles == 30u &&
                  chdr.recorded == 6u && chdr.dropped == 0u &&
                  chdr.trigger_hits == 0u,
              "capture header fields");
        CHECK(a2f_capture_get(&cap, 2, &ev) == 0, "get for event encode");
        a2f_event_encode(&ev, rec);
        CHECK(memcmp(rec, buf1 + A2F_HEADER_SIZE + 2u * A2F_RECORD_SIZE,
                     A2F_RECORD_SIZE) == 0,
              "event encode matches serializer record");
        a2f_event_encode(NULL, rec);
        a2f_capture_header(NULL, &chdr);
        CHECK(chdr.recorded == 0u && chdr.capacity_records == 0u,
              "NULL capture header is zeroed");
    }
    CHECK(st.irq_events == 2 && st.max_irq_gap_cycles == 8, "IRQ window stats");
    CHECK(st.rti_fetches == 1 && st.irq_to_rti_valid == 1 &&
              st.irq_to_rti_cycles == 20,
          "first IRQ (abs 10) to RTI (abs 30) latency");
    CHECK(st.irq_rti_count == 1u && st.irq_rti_min_cycles == 20u &&
              st.irq_rti_max_cycles == 20u && st.irq_rti_sum_cycles == 20u,
          "IRQ/RTI aggregate count/min/max/sum");

    /* Corrupt / truncated rejection. */
    {
        uint8_t bad[256];
        memcpy(bad, buf1, len2);
        bad[0] ^= 0xFFu;
        CHECK(a2f_replay_decode(bad, len2, decoded, 16, &st) == -1, "bad magic rejected");
        memcpy(bad, buf1, len2);
        bad[4] = 0xFFu; bad[5] = 0xFFu;
        CHECK(a2f_replay_decode(bad, len2, decoded, 16, &st) == -1, "bad version rejected");
        CHECK(a2f_replay_decode(buf1, len2 - 1, decoded, 16, &st) == -1,
              "truncated record rejected");
        CHECK(a2f_replay_decode(buf1, 10, decoded, 16, &st) == -1, "truncated header rejected");
        CHECK(a2f_replay_decode(buf1, len2, decoded, 3, &st) == -1,
              "undersized events buffer rejected");
        memcpy(bad, buf1, len2);
        bad[16] ^= 0x01u; /* corrupt total_cycles */
        CHECK(a2f_replay_decode(bad, len2, decoded, 16, &st) == -1, "corrupt total rejected");
        memcpy(bad, buf1, len2);
        bad[8] = 7u; /* record_size != 8 */
        CHECK(a2f_replay_decode(bad, len2, decoded, 16, &st) == -1, "bad record size rejected");
    }

    /* Drop counter survives serialization after wrap. */
    {
        a2f_event_t small[2];
        a2f_capture_t c2;
        a2f_filter_t f;
        uint8_t b[128];
        size_t blen = 0;
        a2f_replay_stats_t st2;
        memset(&f, 0, sizeof(f));
        (void)a2f_capture_init(&c2, small, 2, &f);
        (void)a2f_capture_push(&c2, 10, 0x2000, 0xEA, A2F_FLAG_SYNC);
        (void)a2f_capture_push(&c2, 20, 0x2001, 0xEA, A2F_FLAG_SYNC);
        (void)a2f_capture_push(&c2, 30, 0x2002, 0xEA, A2F_FLAG_SYNC);
        CHECK(a2f_capture_serialize(&c2, b, sizeof(b), &blen) == 0, "serialize wrapped ring");
        CHECK(a2f_replay_decode(b, blen, decoded, 16, &st2) == 0 && st2.dropped == 1 &&
                  st2.records == 2,
              "drop counter roundtrip");
    }
}

static void test_softswitch_transitions(void)
{
    a2f_event_t evs[4];
    a2f_replay_stats_t st;
    size_t i;

    memset(&st, 0, sizeof(st));
    memset(evs, 0, sizeof(evs));
    evs[0].address = 0xC000u; evs[0].flags = A2F_FLAG_IOSEL;
    evs[1].address = 0xC010u; evs[1].flags = A2F_FLAG_IOSEL;
    evs[2].address = 0xC010u; evs[2].flags = A2F_FLAG_IOSEL;
    evs[3].address = 0xC030u; evs[3].flags = A2F_FLAG_WRITE | A2F_FLAG_IOSEL;
    for (i = 0u; i < 4u; i++) {
        a2f_replay_accumulate(&st, &evs[i]);
    }
    CHECK(st.softswitch_count == 4u, "four softswitch records");
    CHECK(st.softswitch_transitions == 2u,
          "two adjacent address changes (C000->C010, C010->C030)");
    /* A slot-I/O record between switches must not count as a switch. */
    memset(&st, 0, sizeof(st));
    evs[1].address = 0xC090u; /* slot I/O, not a softswitch */
    for (i = 0u; i < 4u; i++) {
        a2f_replay_accumulate(&st, &evs[i]);
    }
    /* The $C090 record is slot I/O, so the softswitch subsequence is
     * C000, C010, C030: two adjacent-address transitions either way. */
    CHECK(st.softswitch_count == 3u && st.slot_io_count == 1u &&
              st.softswitch_transitions == 2u,
          "slot-I/O records are skipped by the softswitch sequence");
}

static void test_strict_check_and_encode(void)
{
    a2f_event_t storage[16];
    a2f_capture_t cap;
    uint8_t buf1[256];
    uint8_t bad[256];
    size_t len1 = 0;
    a2f_header_t hdr;
    a2f_replay_stats_t st, st2;
    a2f_check_result_t res;

    build_sample(&cap, storage, 16);
    CHECK(a2f_capture_serialize(&cap, buf1, sizeof(buf1), &len1) == 0,
          "strict sample serialize");

    res = a2f_trace_check(buf1, len1, &hdr, &st);
    CHECK(res.code == A2F_CHECK_OK, "strict check accepts the sample");
    CHECK(hdr.recorded == 6u && hdr.capacity_records == 16u,
          "strict check header outputs");
    CHECK(st.records == 6u && st.total_cycles == 30u,
          "strict check stats outputs");
    memset(&st2, 0, sizeof(st2));
    CHECK(a2f_replay_decode(buf1, len1, NULL, 0, &st2) == 0 &&
              memcmp(&st, &st2, sizeof(st)) == 0,
          "strict check stats = decode stats");

    CHECK(strcmp(a2f_check_name(A2F_CHECK_OK), "ok") == 0 &&
              strcmp(a2f_check_name(A2F_CHECK_BAD_MAGIC), "bad-magic") == 0 &&
              strcmp(a2f_check_name(A2F_CHECK_TOTAL_MISMATCH),
                     "total-mismatch") == 0,
          "verdict names");

    memcpy(bad, buf1, len1);
    bad[10] = 1u; /* reserved */
    CHECK(a2f_trace_check(bad, len1, NULL, NULL).code ==
              A2F_CHECK_BAD_RESERVED,
          "reserved word rejected");

    memcpy(bad, buf1, len1);
    memset(bad + 12, 0, 4); /* capacity_records */
    CHECK(a2f_trace_check(bad, len1, NULL, NULL).code ==
              A2F_CHECK_BAD_CAPACITY,
          "zero capacity rejected");

    memcpy(bad, buf1, len1);
    bad[16] ^= 0x01u; /* total_cycles */
    CHECK(a2f_trace_check(bad, len1, NULL, NULL).code ==
              A2F_CHECK_TOTAL_MISMATCH,
          "total mismatch rejected");

    /* CRC-32 check vector ("123456789" -> 0xCBF43926). */
    CHECK(a2f_crc32(0u, (const uint8_t *)"123456789", 9u) == 0xCBF43926u,
          "crc32 IEEE check vector");
    CHECK(a2f_crc32(0u, NULL, 0u) == 0u && a2f_crc32(5u, NULL, 0u) == 5u,
          "crc32 NULL buffer identity");

    /* Canonical encode round trip + rejections. */
    {
        a2f_event_t evs[16];
        uint8_t enc[256];
        size_t elen = 0;
        size_t i;
        for (i = 0u; i < 6u; i++) {
            CHECK(a2f_capture_get(&cap, i, &evs[i]) == 0, "get for encode");
        }
        hdr.recorded = 6u;
        CHECK(a2f_trace_encode(&hdr, evs, 6u, enc, sizeof(enc), &elen) == 0 &&
                  elen == len1 && memcmp(enc, buf1, len1) == 0,
              "canonical encode = serializer");
        hdr.total_cycles = 31u;
        CHECK(a2f_trace_encode(&hdr, evs, 6u, enc, sizeof(enc), &elen) == -1,
              "encode rejects wrong total");
        hdr.total_cycles = 30u;
        hdr.recorded = 5u;
        CHECK(a2f_trace_encode(&hdr, evs, 6u, enc, sizeof(enc), &elen) == -1,
              "encode rejects count mismatch");
        hdr.recorded = 6u;
        CHECK(a2f_trace_encode(&hdr, evs, 6u, enc, 8u, &elen) == -1 &&
                  elen == len1,
              "encode rejects short buffer with required length");
    }
}

int main(void)
{
    test_budget_and_helpers();
    test_ring_wrap_and_drops();
    test_filter_and_trigger();
    test_cycle_wrap_delta();
    test_softswitch_transitions();
    test_strict_check_and_encode();
    test_roundtrip_and_stats();
    printf("%d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}

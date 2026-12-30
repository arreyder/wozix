/*
 * test_a2fpga_gh18.c — GitHub #18 host tests (A2-1827).
 *
 * (1) Raw expansion-slot R/W polarity (HIGH = READ, LOW = WRITE per the
 *     Apple IIe Reference Manual table 7-19a) mapped bidirectionally to
 *     the normalized A2F_FLAG_WRITE event bit, including through the
 *     a2trace_v1 encode/decode path.
 * (2) The visibility classes: which record flags are physical, which can
 *     only be inferred, and which exist only as an emulator oracle or a
 *     host-synthesized marker.  In particular SYNC is never physical:
 *     slot pin 19 is video composite sync, not the 65C02 opcode-fetch pin.
 * (3) The fabric numbers are still flagged unverified (no synthesis).
 *
 * This binary links the trace/capture/replay sources only.  The compile-
 * time guard below fails if a passive header ever pulls in an active
 * engine (A2-1652 bulkio / A2-1656 reducer): passive observation must be
 * independent of active-DMA feasibility.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_capture.h"
#include "a2fpga_replay.h"

#if defined(A2FPGA_BULKIO_H) || defined(A2FPGA_REDUCER_H)
#error "passive bus-trace headers must not include an active card engine"
#endif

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
/* Raw pin <-> normalized event                                        */
/* ------------------------------------------------------------------ */

static void test_rw_polarity(void)
{
    /* The raw level is HIGH for READ and LOW for WRITE. */
    CHECK(A2F_RW_PIN_READ == 1u, "raw R/W READ is HIGH (1)");
    CHECK(A2F_RW_PIN_WRITE == 0u, "raw R/W WRITE is LOW (0)");
    CHECK(A2F_FLAG_WRITE == 0x01u, "normalized WRITE bit is bit 0");

    /* raw -> normalized */
    CHECK(a2f_rw_pin_to_flags(A2F_RW_PIN_READ) == 0u,
          "raw READ (high) maps to a normalized read");
    CHECK(a2f_rw_pin_to_flags(A2F_RW_PIN_WRITE) == A2F_FLAG_WRITE,
          "raw WRITE (low) maps to the normalized WRITE bit");

    /* normalized -> raw */
    CHECK(a2f_flags_to_rw_pin(0u) == A2F_RW_PIN_READ,
          "normalized read maps back to raw READ (high)");
    CHECK(a2f_flags_to_rw_pin(A2F_FLAG_WRITE) == A2F_RW_PIN_WRITE,
          "normalized write maps back to raw WRITE (low)");

    /* Bidirectional round-trips for both cycle types. */
    for (int pin = 0; pin <= 1; pin++) {
        uint8_t flags = a2f_rw_pin_to_flags((uint8_t)pin);
        CHECK(a2f_flags_to_rw_pin(flags) == (uint8_t)pin,
              "raw -> normalized -> raw is the identity");
    }
    for (int write = 0; write <= 1; write++) {
        uint8_t flags = write ? A2F_FLAG_WRITE : 0u;
        CHECK(a2f_rw_pin_to_flags(a2f_flags_to_rw_pin(flags)) == flags,
              "normalized -> raw -> normalized is the identity");
    }

    /* Other flag bits never leak into the polarity conversion. */
    CHECK(a2f_rw_pin_to_flags((uint8_t)(A2F_RW_PIN_READ | 0x80u)) == 0u,
          "raw conversion ignores non-polarity bits");
    CHECK(a2f_flags_to_rw_pin(A2F_FLAG_IRQ | A2F_FLAG_IOSEL) == A2F_RW_PIN_READ,
          "normalized conversion ignores non-WRITE flags");
    CHECK(a2f_flags_to_rw_pin(A2F_FLAG_WRITE | A2F_FLAG_IRQ) == A2F_RW_PIN_WRITE,
          "normalized WRITE with extra flags still maps to raw WRITE");

    /* Semantic predicates. */
    CHECK(A2F_EV_IS_READ(0u) == 1 && A2F_EV_IS_WRITE(0u) == 0,
          "flags 0 is a READ event");
    CHECK(A2F_EV_IS_WRITE(A2F_FLAG_WRITE) == 1 &&
              A2F_EV_IS_READ(A2F_FLAG_WRITE) == 0,
          "FLAG_WRITE is a WRITE event");
    CHECK(A2F_EV_IS_READ(A2F_FLAG_SYNC) == 1 && A2F_EV_IS_WRITE(A2F_FLAG_SYNC) == 0,
          "a SYNC fetch is a READ");
}

/* The same mapping survives the a2trace_v1 wire format: capture a 4-cycle
 * READ/WRITE/READ/WRITE stream from raw pin levels, encode, decode, and
 * recover both the normalized flags and the raw pin levels. */
static void test_polarity_through_wire(void)
{
    a2f_event_t ring[4];
    a2f_event_t out[4];
    a2f_capture_t cap;
    a2f_header_t hdr;
    uint8_t buf[A2F_HEADER_SIZE + 4u * A2F_RECORD_SIZE];
    size_t blen = 0;

    static const uint8_t pins[4] = {A2F_RW_PIN_READ, A2F_RW_PIN_WRITE,
                                    A2F_RW_PIN_READ, A2F_RW_PIN_WRITE};
    static const uint16_t addrs[4] = {0xC000u, 0xC030u, 0x2000u, 0xFFFEu};
    static const uint8_t data[4] = {0xAAu, 0x55u, 0xEAu, 0x40u};

    CHECK(a2f_capture_init(&cap, ring, 4u, NULL) == 0, "capture init");
    for (int i = 0; i < 4; i++) {
        uint8_t flags = a2f_rw_pin_to_flags(pins[i]);
        CHECK(a2f_capture_push(&cap, (uint32_t)(10 * (i + 1)), addrs[i],
                               data[i], flags) == A2F_PUSH_CAPTURED,
              "cycle captured");
    }
    CHECK(cap.count == 4u, "four records captured");

    memset(&hdr, 0, sizeof(hdr));
    hdr.version = A2F_FORMAT_VERSION;
    hdr.capacity_records = 4u;
    hdr.total_cycles = 30u; /* first delta is 0, then 10+10+10 */
    hdr.recorded = 4u;
    CHECK(a2f_trace_encode(&hdr, ring, 4u, buf, sizeof(buf), &blen) == 0,
          "encode polarity stream");
    CHECK(blen == A2F_HEADER_SIZE + 4u * A2F_RECORD_SIZE, "encoded length");
    CHECK(a2f_replay_decode(buf, blen, out, 4u, NULL) == 0,
          "decode polarity stream");

    for (int i = 0; i < 4; i++) {
        CHECK(out[i].flags == ring[i].flags, "decoded flags preserve polarity");
        CHECK(a2f_flags_to_rw_pin(out[i].flags) == pins[i],
              "decoded normalized event recovers the raw R/W pin level");
        if (pins[i] == A2F_RW_PIN_READ) {
            CHECK(A2F_EV_IS_READ(out[i].flags), "decoded cycle is a READ");
        } else {
            CHECK(A2F_EV_IS_WRITE(out[i].flags), "decoded cycle is a WRITE");
        }
    }
    CHECK(A2F_EV_IS_READ(out[0].flags) && A2F_EV_IS_READ(out[2].flags),
          "READ cycles round-trip as reads");
}

/* ------------------------------------------------------------------ */
/* Visibility matrix                                                   */
/* ------------------------------------------------------------------ */

static void test_visibility(void)
{
    struct case_s {
        uint8_t         bit;
        a2f_visibility_t vis;
        const char     *name;
        const char     *why;
    };
    static const struct case_s cases[] = {
        {A2F_FLAG_WRITE,  A2F_VIS_PHYSICAL,   "physical",
         "raw R/W pin 18 (normalized)"},
        {A2F_FLAG_SYNC,   A2F_VIS_EMU_ORACLE, "emu-oracle-only",
         "slot pin 19 is video sync; the CPU SYNC pin is not on the slot"},
        {A2F_FLAG_IRQ,    A2F_VIS_PHYSICAL,   "physical", "slot IRQ level"},
        {A2F_FLAG_RESET,  A2F_VIS_PHYSICAL,   "physical", "slot RES level"},
        {A2F_FLAG_IOSEL,  A2F_VIS_PHYSICAL,   "physical", "slot IOSEL pin"},
        {A2F_FLAG_DEVSEL, A2F_VIS_PHYSICAL,   "physical", "slot DEVSEL pin"},
        {A2F_FLAG_MARKER, A2F_VIS_HOST_SYNTH, "host-synthesized",
         "capturer marker, not a sampled bus cycle"},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        CHECK(a2f_flag_visibility(cases[i].bit) == cases[i].vis, cases[i].why);
        CHECK(strcmp(a2f_visibility_name(cases[i].vis), cases[i].name) == 0,
              "visibility class name");
    }

    /* The two GitHub #18 truths, asserted as invariants. */
    CHECK(a2f_flag_visibility(A2F_FLAG_SYNC) != A2F_VIS_PHYSICAL,
          "SYNC is never a directly sensed slot signal");
    CHECK(a2f_flag_visibility(A2F_FLAG_WRITE) == A2F_VIS_PHYSICAL,
          "R/W is a physical slot signal");
    CHECK(a2f_flag_visibility(0u) == A2F_VIS_UNKNOWN, "no flag -> unknown");
    CHECK(a2f_flag_visibility(0x80u) == A2F_VIS_UNKNOWN,
          "reserved bit is not a known flag");
    CHECK(strcmp(a2f_visibility_name(A2F_VIS_INFERRED), "inferred") == 0,
          "inferred class name");
    CHECK(strcmp(a2f_visibility_name(A2F_VIS_UNKNOWN), "unknown") == 0,
          "unknown class name");
    CHECK(strcmp(a2f_visibility_name((a2f_visibility_t)99), "unknown") == 0,
          "out-of-range class name");
}

/* ------------------------------------------------------------------ */
/* Unverified budget marker                                            */
/* ------------------------------------------------------------------ */

static void test_budget_provenance(void)
{
    CHECK(A2F_BUDGET_VERIFIED == 0,
          "fabric/BRAM numbers are unverified until a synthesis baseline");
    CHECK(A2F_BUDGET_FABRIC_LUT == 10000u, "v0.1 assumed 10k-LUT class");
    CHECK(A2F_BUDGET_RING_BRAM_KIB == 64u, "v0.1 assumed 64 KiB ring");
    CHECK(a2f_budget_check() == 1, "v0.1 arithmetic is internally consistent");
}

int main(void)
{
    test_rw_polarity();
    test_polarity_through_wire();
    test_visibility();
    test_budget_provenance();
    printf("%d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}

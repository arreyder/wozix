/*
 * Bounded malformed-frame and mutation fuzzing for a2trace_v1.
 *
 * Every case is deterministic and bounded. The strict checker must
 * return the exact verdict for each of the 17 targeted malformations
 * (truncated header/record, bad magic/version/header-len/record-size/
 * reserved, count/capacity/flag/marker/total violations), three
 * accepted marker/flag combinations must stay accepted, and a
 * 2048-step pseudorandom single-bit sweep over a valid capture must
 * never crash and must stay consistent with the structural decoder.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_capture.h"
#include "a2fpga_replay.h"
#include "a2fpga_synth.h"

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

static a2f_event_t g_ring[A2F_BUDGET_RING_RECORDS];
static a2f_event_t g_events[A2F_BUDGET_RING_RECORDS];
static uint8_t g_base[65584];
static uint8_t g_mut[65584];
static size_t g_len;

#define REC_OFF(i) (A2F_HEADER_SIZE + (size_t)(i) * A2F_RECORD_SIZE)

static a2f_check_result_t check(const uint8_t *buf, size_t len)
{
    return a2f_trace_check(buf, len, NULL, NULL);
}

static a2f_check_result_t check_mut(size_t len)
{
    return check(g_mut, len);
}

static void expect(const a2f_check_t code, size_t len, const char *what)
{
    a2f_check_result_t res = check_mut(len);
    checks++;
    if (res.code != code) {
        failures++;
        printf("FAIL %s:%d: %s (want %s got %s)\n", __FILE__, __LINE__, what,
               a2f_check_name(code), a2f_check_name(res.code));
    }
}

static uint32_t rnd(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

static void build_base(void)
{
    a2f_capture_t cap;
    CHECK(a2f_capture_init(&cap, g_ring, 1024, NULL) == 0, "base init");
    CHECK(a2f_synth_run(&cap, A2F_SCENE_SLOT_IO, 7u, 0) == 0, "base synth");
    CHECK(a2f_capture_serialize(&cap, g_base, sizeof(g_base), &g_len) == 0,
          "base serialize");
    CHECK(g_len > A2F_HEADER_SIZE + 16u, "base is non-trivial");
}

static void test_targeted(void)
{
    a2f_check_result_t res;

    CHECK(check(g_base, g_len).code == A2F_CHECK_OK, "base strict check ok");

    /* Truncated header. */
    expect(A2F_CHECK_TRUNC_HEADER, 0u, "empty file");
    expect(A2F_CHECK_TRUNC_HEADER, 1u, "one byte");
    expect(A2F_CHECK_TRUNC_HEADER, A2F_HEADER_SIZE - 1u, "short header");
    CHECK(check(NULL, 0u).code == A2F_CHECK_TRUNC_HEADER, "NULL buffer");

    /* Header field mutations. */
    memcpy(g_mut, g_base, g_len);
    g_mut[0] ^= 0x01u;
    expect(A2F_CHECK_BAD_MAGIC, g_len, "bad magic");

    memcpy(g_mut, g_base, g_len);
    g_mut[4] = 0x02u;
    expect(A2F_CHECK_BAD_VERSION, g_len, "bad version");

    memcpy(g_mut, g_base, g_len);
    g_mut[6] = 47u;
    expect(A2F_CHECK_BAD_HEADER_LEN, g_len, "bad header_len");

    memcpy(g_mut, g_base, g_len);
    g_mut[8] = 9u;
    expect(A2F_CHECK_BAD_RECORD_SIZE, g_len, "bad record_size");

    memcpy(g_mut, g_base, g_len);
    g_mut[10] = 1u; /* reserved */
    expect(A2F_CHECK_BAD_RESERVED, g_len, "nonzero reserved");

    /* Truncated record (payload not a multiple of 8). */
    memcpy(g_mut, g_base, g_len);
    expect(A2F_CHECK_TRUNC_RECORD, g_len - 4u, "half record");

    /* Header/payload count disagreement. */
    memcpy(g_mut, g_base, g_len);
    g_mut[24] ^= 0x01u; /* recorded */
    expect(A2F_CHECK_COUNT_MISMATCH, g_len, "recorded mismatch");

    /* Capacity violations. */
    memcpy(g_mut, g_base, g_len);
    memset(g_mut + 12, 0, 4); /* capacity_records = 0 */
    expect(A2F_CHECK_BAD_CAPACITY, g_len, "zero capacity");

    memcpy(g_mut, g_base, g_len);
    g_mut[12] = 1u; /* capacity_records = 1 < recorded */
    g_mut[13] = 0u;
    g_mut[14] = 0u;
    g_mut[15] = 0u;
    expect(A2F_CHECK_BAD_CAPACITY, g_len, "recorded > capacity");

    /* Flag/address consistency on a RAM (non-I/O) record. */
    memcpy(g_mut, g_base, g_len);
    g_mut[REC_OFF(0) + 7] = A2F_FLAG_IOSEL;
    expect(A2F_CHECK_BAD_FLAGS, g_len, "IOSEL on a non-I/O address");

    memcpy(g_mut, g_base, g_len);
    g_mut[REC_OFF(0) + 7] = A2F_FLAG_DEVSEL;
    expect(A2F_CHECK_BAD_FLAGS, g_len, "DEVSEL without IOSEL");

    /* Marker integrity. */
    memcpy(g_mut, g_base, g_len);
    g_mut[REC_OFF(1) + 7] = A2F_FLAG_MARKER;
    g_mut[REC_OFF(1) + 6] = 0x00u;
    expect(A2F_CHECK_BAD_MARKER, g_len, "marker with bad data");

    memcpy(g_mut, g_base, g_len);
    g_mut[REC_OFF(1) + 7] = A2F_FLAG_MARKER | A2F_FLAG_SYNC;
    g_mut[REC_OFF(1) + 6] = A2F_MARKER_OVERFLOW;
    expect(A2F_CHECK_BAD_MARKER, g_len, "marker carrying SYNC");

    /* Valid markers and valid flag combinations stay accepted. */
    memcpy(g_mut, g_base, g_len);
    g_mut[REC_OFF(1) + 7] = A2F_FLAG_MARKER;
    g_mut[REC_OFF(1) + 6] = A2F_MARKER_OVERFLOW;
    expect(A2F_CHECK_OK, g_len, "valid overflow marker accepted");

    memcpy(g_mut, g_base, g_len);
    g_mut[REC_OFF(2) + 7] = A2F_FLAG_MARKER;
    g_mut[REC_OFF(2) + 6] = A2F_MARKER_TRIGGER;
    expect(A2F_CHECK_OK, g_len, "valid trigger marker accepted");

    memcpy(g_mut, g_base, g_len);
    g_mut[REC_OFF(0) + 7] = A2F_FLAG_SYNC | A2F_FLAG_WRITE;
    expect(A2F_CHECK_OK, g_len, "write+sync combination accepted");

    /* Total-cycles disagreement. */
    memcpy(g_mut, g_base, g_len);
    g_mut[16] ^= 0x01u;
    expect(A2F_CHECK_TOTAL_MISMATCH, g_len, "total mismatch");

    /* A permissive decoder must still reject the structural failures. */
    res = check_mut(g_len);
    CHECK(res.code == A2F_CHECK_TOTAL_MISMATCH, "last mutation state");
    CHECK(a2f_replay_decode(g_mut, g_len, g_events, A2F_BUDGET_RING_RECORDS,
                            NULL) == -1,
          "decode rejects total mismatch");
    CHECK(a2f_replay_decode(NULL, 0u, g_events, A2F_BUDGET_RING_RECORDS,
                            NULL) == -1,
          "decode rejects NULL buffer");
    (void)res;
}

static void test_sweep(void)
{
    uint32_t seed;
    unsigned iter;

    for (seed = 1u; seed <= 8u; seed++) {
        uint32_t s = seed;
        for (iter = 0u; iter < 256u; iter++) {
            a2f_check_result_t res;
            size_t pos;
            memcpy(g_mut, g_base, g_len);
            pos = (size_t)(rnd(&s) % (uint32_t)g_len);
            g_mut[pos] ^= (uint8_t)(1u << (rnd(&s) & 7u));
            res = check_mut(g_len);
            checks++;
            if (!(res.code >= A2F_CHECK_OK &&
                  res.code <= A2F_CHECK_TOTAL_MISMATCH)) {
                failures++;
                printf("FAIL %s:%d: sweep verdict out of range\n", __FILE__,
                       __LINE__);
            }
            if (res.code == A2F_CHECK_OK) {
                CHECK(a2f_replay_decode(g_mut, g_len, g_events,
                                        A2F_BUDGET_RING_RECORDS, NULL) == 0,
                      "check/decode agree on accepted mutation");
            }
        }
    }
}

static void test_names(void)
{
    a2f_check_t code;
    int nonnull = 0;

    for (code = A2F_CHECK_OK; code <= A2F_CHECK_TOTAL_MISMATCH;
         code = (a2f_check_t)(code + 1)) {
        const char *name = a2f_check_name(code);
        CHECK(name != NULL && name[0] != '\0', "verdict name");
        if (name != NULL) {
            nonnull++;
        }
    }
    CHECK(nonnull == A2F_CHECK_TOTAL_MISMATCH + 1, "verdict name count");
}

int main(void)
{
    build_base();
    test_targeted();
    test_sweep();
    test_names();

    printf("fuzz: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}

/* test_wpu_trace_wsp.c — HOST end-to-end loopback for WSP_SVC_TRACE.
 *
 * Runs a real hand-assembled 65C02 program on the vendored cycle-stepped
 * vrEmu6502 core (the same core tools/a2emu65 uses), taps every bus
 * cycle into the trace service's a2fpga_trace capture ring, and drives
 * the WSP frames (TRACE_ARM / TRACE_STATUS / TRACE_DRAIN_CHUNK /
 * TRACE_RESET) through the real wpu_proto parser + CRC-16 framing over
 * the bounded SPSC rings. The drained chunks are rebuilt into an
 * a2trace_v1 file from the TRACE_STATUS header fields and must match
 * a2f_capture_serialize() byte-for-byte and pass a2f_trace_check().
 *
 * Also covered: legacy PING/CAPS/ECHO/RESET on the same rings with the
 * trace hook attached; filter-descriptor wire roundtrip and per-filter
 * captured-record invariants; ARM/RESET semantics; ring wraparound over
 * the wire; and malformed-frame / bounds rejection with exact statuses
 * (bad CRC/version/len/type, truncated frames + recovery, drain bounds,
 * TX-ring overflow drops whole frames and never splits them).
 *
 * Deterministic; the code under test performs no dynamic allocation
 * (the vendored CPU fixture does, and ASan/UBSan cover both).
 */
#define VR_EMU_6502_STATIC
#include "vrEmu6502.h"

#include <stdio.h>
#include <string.h>

#include "wpu_abi.h"
#include "wpu_bsp.h"
#include "wpu_trace_svc.h"
#include "a2fpga_capture.h"
#include "a2fpga_replay.h"
#include "../../wpu-fpga/test/vr6502_fixture.h"

static int checks = 0, failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

/* --- bus + wire scaffolding --------------------------------------------- */

#define RING_CAP 2048u
static uint8_t rx_storage[RING_CAP], tx_storage[RING_CAP];
static wpu_ring_t rx_ring, tx_ring;
static wpu_proto_t proto;
static a2f_event_t trace_storage[4096];
static wpu_trace_svc_t svc;
static uint8_t g_seq = 0u;
static unsigned g_last_chunks = 0u;

static void setup(size_t capacity)
{
    CHECK(wpu_ring_init(&rx_ring, rx_storage, RING_CAP) == 0);
    CHECK(wpu_ring_init(&tx_ring, tx_storage, RING_CAP) == 0);
    wpu_proto_init(&proto, wpu_board_a2pico2());
    CHECK(wpu_trace_svc_init(&svc, trace_storage, capacity) == 0);
    CHECK(wpu_trace_svc_attach(&svc, &proto) == 0);
}

static void pump(void)
{
    while (wpu_proto_pump(&proto, &rx_ring, &tx_ring, 4096u) != 0u) {
    }
}

/* Parse exactly one response frame out of the TX ring.  Returns 0 and
 * fills the fields, or a negative code for a malformed frame.  The CRC
 * is recomputed independently of the parser. */
static int get_resp(uint8_t *type, uint8_t *seq, uint8_t *status,
                    uint8_t *payload, uint16_t *plen)
{
    uint8_t hdr[WPU_HDR_LEN];
    uint8_t crc_bytes[WPU_CRC_LEN];
    uint8_t buf[WPU_FRAME_MAX];
    uint16_t len, want;

    if (wpu_ring_read(&tx_ring, hdr, WPU_HDR_LEN) != WPU_HDR_LEN) {
        return -1;
    }
    if (hdr[WPU_OFF_MAGIC0] != WPU_MAGIC0 ||
        hdr[WPU_OFF_MAGIC1] != WPU_MAGIC1) {
        return -2;
    }
    if (hdr[WPU_OFF_VERSION] != WPU_ABI_WIRE_VERSION) {
        return -3;
    }
    len = wpu_rd16(&hdr[WPU_OFF_LEN]);
    if (len > WPU_PAYLOAD_MAX) {
        return -4;
    }
    if (len != 0u && wpu_ring_read(&tx_ring, payload, len) != len) {
        return -5;
    }
    if (wpu_ring_read(&tx_ring, crc_bytes, WPU_CRC_LEN) != WPU_CRC_LEN) {
        return -6;
    }
    memcpy(buf, hdr, WPU_HDR_LEN);
    if (len != 0u) {
        memcpy(&buf[WPU_HDR_LEN], payload, len);
    }
    want = wpu_crc16(buf, (size_t)WPU_HDR_LEN + len);
    if (want != wpu_rd16(crc_bytes)) {
        return -7;
    }
    *type = hdr[WPU_OFF_TYPE];
    *seq = hdr[WPU_OFF_SEQ];
    *status = hdr[WPU_OFF_STATUS];
    *plen = len;
    return 0;
}

static int call_raw(uint8_t type, const uint8_t *pl, uint16_t len,
                    uint8_t *rtype, uint8_t *rst, uint8_t *out,
                    uint16_t *outlen)
{
    static uint8_t scratch[WPU_PAYLOAD_MAX];
    uint16_t scratch_len = 0u;
    uint8_t rseq;
    int rc;

    if (out == NULL) {
        out = scratch;
    }
    if (outlen == NULL) {
        outlen = &scratch_len;
    }
    g_seq++;
    if (!wpu_proto_send(&proto, &rx_ring, type, g_seq, 0u, pl, len)) {
        return -1;
    }
    pump();
    rc = get_resp(rtype, &rseq, rst, out, outlen);
    if (rc != 0) {
        return rc;
    }
    if (rseq != g_seq) {
        return -2;
    }
    if (wpu_ring_count(&tx_ring) != 0u) {
        return -3;
    }
    return 0;
}

static int call_trace(uint8_t type, const uint8_t *pl, uint16_t len,
                      uint8_t *rst, uint8_t *out, uint16_t *outlen)
{
    uint8_t rtype;
    int rc = call_raw(type, pl, len, &rtype, rst, out, outlen);

    if (rc != 0) {
        return rc;
    }
    if (rtype != WPU_TR_RSP(type)) {
        return -4;
    }
    return 0;
}

/* --- 65C02 fixture (cycle-stepped vrEmu6502) ---------------------------- */

static uint8_t g_mem[65536];
static uint32_t g_cycle;
static VrEmu6502 *g_cpu;
static int g_irq_arm;
static int g_irq_raised;
static int g_rti_seen;
static uint32_t g_rti_cycle;
static unsigned g_fetches;
static unsigned g_bus_records;

/* The prologue initializes P and SP explicitly: vrEmu6502New() leaves
 * flags/SP untouched (Reset only edits them), so a fixture that never
 * ran SEI/CLV/CLC/LDX/TXS is not reproducible across CPU instances. */
/* Body only; vr6502_fixture_load() prepends the P/SP prologue at $0300
 * and entry is $0306 (see vr6502_fixture.h). */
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

    wpu_trace_svc_push(&svc, g_cycle, addr, data, flags);
    g_bus_records++;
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
        v = (addr == 0xC000u) ? 0xB3u : 0x00u;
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

#define FIXTURE_MAX_TICKS 4000u
#define FIXTURE_RTI_SLACK 24u

static void fixture_run(void)
{
    uint32_t i;

    memset(g_mem, 0, sizeof(g_mem));
    /* body is copied by vr6502_fixture_load below (prologue + body) */
    memcpy(g_mem + 0x0400, g_handler, sizeof(g_handler));
    g_mem[0xFFFE] = 0x00u;
    g_mem[0xFFFF] = 0x04u;
    g_cycle = 0;
    g_irq_arm = 0;
    g_irq_raised = 0;
    g_rti_seen = 0;
    g_rti_cycle = 0;
    g_fetches = 0;
    g_bus_records = 0;

    g_cpu = vrEmu6502New(CPU_W65C02, bus_read, bus_write);
    vrEmu6502SetPC(
        g_cpu, vr6502_fixture_load(g_mem, 0x0300, g_prog, sizeof(g_prog)));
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

/* --- drain + rebuild ---------------------------------------------------- */

static uint8_t g_drained[65584];
static a2f_event_t g_drained_events[4096];

/* Walk TRACE_DRAIN_CHUNK until `last` and rebuild an a2trace_v1 file
 * from the TRACE_STATUS header fields.  Returns the file length or 0. */
static size_t drain_all(uint8_t *out, size_t out_cap)
{
    static const a2f_filter_t none = {0};
    uint8_t pl[WPU_PAYLOAD_MAX];
    uint16_t n = 0u;
    uint8_t st = 0u;
    a2f_header_t hdr;
    uint32_t count, got = 0u;
    int last = 0;
    size_t len = 0u;

    (void)none;
    CHECK(call_trace(WPU_TR_T_STATUS, NULL, 0u, &st, pl, &n) == 0 && st == WPU_TRST_OK);
    CHECK(n == WPU_TR_STATUS_LEN);
    hdr.version = A2F_FORMAT_VERSION;
    hdr.capacity_records = wpu_rd16(&pl[WPU_TR_ST_OFF_CAPACITY]);
    hdr.total_cycles = wpu_rd64(&pl[WPU_TR_ST_OFF_TOTAL_CYC]);
    hdr.dropped = wpu_rd64(&pl[WPU_TR_ST_OFF_DROPPED]);
    hdr.trigger_hits = wpu_rd64(&pl[WPU_TR_ST_OFF_TRIGGERS]);
    count = wpu_rd16(&pl[WPU_TR_ST_OFF_COUNT]);
    CHECK(wpu_rd16(&pl[WPU_TR_ST_OFF_MAX_CHUNK]) == WPU_TR_DRAIN_MAX_RECORDS);

    g_last_chunks = 0u;
    while (!last) {
        uint8_t req[WPU_TR_DRAIN_REQ_LEN];
        uint32_t start, cnt, i;

        wpu_wr32(req, got);
        req[4] = 0u; /* as many records as fit */
        CHECK(call_trace(WPU_TR_T_DRAIN, req, sizeof(req), &st, pl, &n) == 0);
        CHECK(st == WPU_TRST_OK);
        start = wpu_rd32(&pl[0]);
        cnt = wpu_rd16(&pl[4]);
        CHECK(start == got);
        CHECK(cnt <= WPU_TR_DRAIN_MAX_RECORDS);
        CHECK(n == WPU_TR_DRAIN_RSP_HDR + cnt * A2F_RECORD_SIZE);
        for (i = 0u; i < cnt; i++) {
            const uint8_t *r = &pl[WPU_TR_DRAIN_RSP_HDR + i * A2F_RECORD_SIZE];
            a2f_event_t ev;
            ev.delta_cycles = wpu_rd32(r);
            ev.address = wpu_rd16(r + 4);
            ev.data = r[6];
            ev.flags = r[7];
            CHECK(got + i < 4096u);
            g_drained_events[got + i] = ev;
        }
        got += cnt;
        last = pl[6] != 0u;
        g_last_chunks++;
        if (cnt == 0u && last) {
            break;
        }
    }
    CHECK(got == count);
    hdr.recorded = count;
    CHECK(a2f_trace_encode(&hdr, g_drained_events, (size_t)got, out, out_cap,
                           &len) == 0);
    return len;
}

/* Serialize the service's live ring directly and compare. */
static void check_wire_matches_direct(void)
{
    uint8_t direct[65584];
    size_t dlen = 0u, wlen;

    CHECK(a2f_capture_serialize(&svc.cap, direct, sizeof(direct), &dlen) == 0);
    wlen = drain_all(g_drained, sizeof(g_drained));
    CHECK(wlen == dlen);
    CHECK(dlen != 0u && memcmp(direct, g_drained, dlen) == 0);
    CHECK(a2f_trace_check(g_drained, wlen, NULL, NULL).code == A2F_CHECK_OK);
}

/* --- tests -------------------------------------------------------------- */

static void test_constants(void)
{
    CHECK(WPU_TR_T_ARM == 0x30u && WPU_TR_T_STATUS == 0x31u);
    CHECK(WPU_TR_T_DRAIN == 0x32u && WPU_TR_T_RESET == 0x33u);
    CHECK(WPU_TR_RSP(WPU_TR_T_ARM) == 0xB0u);
    CHECK(WPU_TR_ARM_LEN == 15u && WPU_TR_DRAIN_REQ_LEN == 5u);
    CHECK(WPU_TR_STATUS_LEN == 56u);
    CHECK(WPU_TR_DRAIN_RSP_HDR == 8u);
    CHECK(WPU_TR_DRAIN_MAX_RECORDS == 31u);
    CHECK(WPU_TRST_BAD_PAYLOAD == 0x40u && WPU_TRST_BAD_INDEX == 0x42u);
    CHECK(WPU_CAP_TRACE == (1u << 10));
    CHECK((wpu_board_a2pico2()->caps & WPU_CAP_TRACE) != 0u);
    CHECK((wpu_board_cogs()->caps & WPU_CAP_TRACE) != 0u);
    CHECK(wpu_rd64((const uint8_t *)"\x01\x02\x03\x04\x05\x06\x07\x08") ==
          0x0807060504030201ull);
}

static void test_legacy_with_hook(void)
{
    uint8_t out[WPU_PAYLOAD_MAX];
    uint8_t rt, st;
    uint16_t n;

    setup(1024u);

    CHECK(call_raw(WPU_T_PING, NULL, 0u, &rt, &st, out, &n) == 0);
    CHECK(rt == WPU_T_PONG && st == WPU_ST_OK && n == 0u);

    CHECK(call_raw(WPU_T_CAPS, NULL, 0u, &rt, &st, out, &n) == 0);
    CHECK(rt == WPU_T_CAPS_RSP && st == WPU_ST_OK &&
          n == WPU_CAPS_PAYLOAD_LEN);
    CHECK((wpu_rd32(&out[WPU_CAPS_OFF_CAPS]) & WPU_CAP_TRACE) != 0u);

    {
        static const uint8_t echo[] = {1u, 2u, 3u};
        CHECK(call_raw(WPU_T_ECHO, echo, 3u, &rt, &st, out, &n) == 0);
        CHECK(rt == WPU_T_ECHO_RSP && n == 3u && memcmp(out, echo, 3u) == 0);
    }

    CHECK(call_raw(WPU_T_RESET, NULL, 0u, &rt, &st, out, &n) == 0);
    CHECK(rt == WPU_T_ACK && st == WPU_ST_RESET);
    CHECK(svc.arm_count == 0u && svc.error_count == 0u);
}

static void test_wire_roundtrip(void)
{
    static const a2f_filter_t none = {0};
    uint8_t enc[WPU_TR_ARM_LEN];
    uint8_t st = 0u;
    uint16_t n = 0u;

    setup(1024u);
    wpu_trace_arm_encode(&none, enc);
    CHECK(call_trace(WPU_TR_T_ARM, enc, sizeof(enc), &st, NULL, &n) == 0);
    CHECK(st == WPU_TRST_OK && svc.armed == 1u && svc.arm_count == 1u);

    fixture_run();
    CHECK(g_bus_records > 64u); /* the fixture is a real 5-iteration loop */
    CHECK(g_fetches >= 30u);

    check_wire_matches_direct();
    CHECK(g_last_chunks >= 2u); /* >31 records: the drain really chunked */
    CHECK(svc.cap.seen == g_bus_records);
    CHECK(svc.cap.captured == g_bus_records);
    CHECK(svc.cap.dropped == 0u);

    {
        a2f_replay_stats_t stats;
        size_t wlen = drain_all(g_drained, sizeof(g_drained));
        CHECK(wlen != 0u);
        CHECK(a2f_replay_decode(g_drained, wlen, g_drained_events, 4096u,
                                &stats) == 0);
        CHECK(stats.rti_fetches == 1u && stats.irq_to_rti_valid == 1);
        CHECK(stats.opcode_fetches == g_fetches);
    }
}

static void test_wire_filters(void)
{
    static const a2f_filter_t sync_only = {
        0, 0, 0, A2F_IO_ANY, A2F_FLAG_SYNC, A2F_FLAG_SYNC,
        A2F_TRIG_OFF, 0, 0, 0};
    static const a2f_filter_t c0xx_iosel = {
        1, 0xC000u, 0xC0FFu, A2F_IO_ONLY_C0XX, A2F_FLAG_IOSEL, A2F_FLAG_IOSEL,
        A2F_TRIG_OFF, 0, 0, 0};
    static const a2f_filter_t trig_irq = {
        0, 0, 0, A2F_IO_ANY, 0, 0, A2F_TRIG_ONLY, A2F_FLAG_IRQ, A2F_FLAG_IRQ,
        0};
    static const a2f_filter_t win_irq = {
        0, 0, 0, A2F_IO_ANY, 0, 0, A2F_TRIG_WINDOW, A2F_FLAG_IRQ,
        A2F_FLAG_IRQ, 4};
    static const struct {
        const char *name;
        const a2f_filter_t *f;
    } cases[] = {
        {"sync-only", &sync_only},
        {"c0xx-iosel", &c0xx_iosel},
        {"trigger-irq", &trig_irq},
        {"window-irq-4", &win_irq},
    };
    size_t c;

    for (c = 0u; c < sizeof(cases) / sizeof(cases[0]); c++) {
        a2f_filter_t dec;
        uint8_t field = 0u;
        uint8_t enc[WPU_TR_ARM_LEN];
        uint8_t st = 0u;
        size_t i;

        setup(1024u);
        wpu_trace_arm_encode(cases[c].f, enc);
        CHECK(wpu_trace_arm_decode(enc, sizeof(enc), &dec, &field) ==
              WPU_TRST_OK);
        CHECK(field == 0u);
        CHECK(memcmp(&dec, cases[c].f, sizeof(dec)) == 0);
        CHECK(call_trace(WPU_TR_T_ARM, enc, sizeof(enc), &st, NULL, NULL) == 0);
        CHECK(st == WPU_TRST_OK);
        fixture_run();

        for (i = 0u; i < a2f_capture_count(&svc.cap); i++) {
            a2f_event_t ev;
            CHECK(a2f_capture_get(&svc.cap, i, &ev) == 0);
            if (strcmp(cases[c].name, "sync-only") == 0) {
                CHECK((ev.flags & A2F_FLAG_SYNC) != 0u);
            }
            if (strcmp(cases[c].name, "c0xx-iosel") == 0) {
                CHECK((ev.address & 0xFF00u) == 0xC000u);
            }
            if (strcmp(cases[c].name, "trigger-irq") == 0) {
                CHECK((ev.flags & A2F_FLAG_IRQ) != 0u);
            }
        }
        if (strcmp(cases[c].name, "trigger-irq") == 0) {
            CHECK(svc.cap.trigger_hits == a2f_capture_count(&svc.cap));
            CHECK(a2f_capture_count(&svc.cap) > 0u);
        }
        if (strcmp(cases[c].name, "window-irq-4") == 0) {
            CHECK(svc.cap.trigger_hits > 0u);
            CHECK(a2f_capture_count(&svc.cap) >= svc.cap.trigger_hits);
        }
        check_wire_matches_direct();
    }
}

static void test_arm_reset_semantics(void)
{
    static const a2f_filter_t none = {0};
    uint8_t enc[WPU_TR_ARM_LEN];
    uint8_t st = 0u;
    uint16_t n = 0u;

    setup(1024u);
    wpu_trace_arm_encode(&none, enc);
    CHECK(call_trace(WPU_TR_T_ARM, enc, sizeof(enc), &st, NULL, NULL) == 0);
    fixture_run();
    CHECK(a2f_capture_count(&svc.cap) > 0u);

    /* Re-arm restarts the capture. */
    CHECK(call_trace(WPU_TR_T_ARM, enc, sizeof(enc), &st, NULL, NULL) == 0);
    CHECK(st == WPU_TRST_OK && a2f_capture_count(&svc.cap) == 0u);
    CHECK(svc.arm_count == 2u);

    /* Disarmed pushes are ignored. */
    wpu_trace_svc_disarm(&svc);
    wpu_trace_svc_push(&svc, 1u, 0x2000u, 0xEAu, A2F_FLAG_SYNC);
    CHECK(a2f_capture_count(&svc.cap) == 0u && svc.cap.seen == 0u);

    /* RESET clears + disarms and is idempotent. */
    CHECK(call_trace(WPU_TR_T_RESET, NULL, 0u, &st, NULL, NULL) == 0);
    CHECK(st == WPU_TRST_OK && svc.armed == 0u && svc.reset_count == 1u);
    wpu_trace_svc_push(&svc, 2u, 0x2000u, 0xEAu, A2F_FLAG_SYNC);
    CHECK(a2f_capture_count(&svc.cap) == 0u);
    CHECK(call_trace(WPU_TR_T_STATUS, NULL, 0u, &st, g_drained, &n) == 0);
    CHECK(st == WPU_TRST_OK && n == WPU_TR_STATUS_LEN);
    CHECK(g_drained[WPU_TR_ST_OFF_ARMED] == 0u);
    CHECK(wpu_rd16(&g_drained[WPU_TR_ST_OFF_COUNT]) == 0u);

    /* Empty drain: count 0, last 1. */
    {
        uint8_t req[WPU_TR_DRAIN_REQ_LEN];
        uint8_t rtype;
        wpu_wr32(req, 0u);
        req[4] = 0u;
        CHECK(call_raw(WPU_TR_T_DRAIN, req, sizeof(req), &rtype, &st,
                       g_drained, &n) == 0);
        CHECK(rtype == WPU_TR_RSP(WPU_TR_T_DRAIN) && st == WPU_TRST_OK);
        CHECK(wpu_rd16(&g_drained[4]) == 0u && g_drained[6] == 1u);
    }
}

static void test_wrap_over_wire(void)
{
    static const a2f_filter_t none = {0};
    uint8_t enc[WPU_TR_ARM_LEN];
    uint8_t st = 0u;

    setup(64u);
    wpu_trace_arm_encode(&none, enc);
    CHECK(call_trace(WPU_TR_T_ARM, enc, sizeof(enc), &st, NULL, NULL) == 0);
    fixture_run();
    CHECK(svc.cap.dropped > 0u);
    CHECK(svc.cap.dropped == svc.cap.seen - 64u);
    {
        uint8_t pl[WPU_PAYLOAD_MAX];
        uint16_t n = 0u;
        CHECK(call_trace(WPU_TR_T_STATUS, NULL, 0u, &st, pl, &n) == 0);
        CHECK(wpu_rd16(&pl[WPU_TR_ST_OFF_COUNT]) == 64u);
        CHECK(wpu_rd64(&pl[WPU_TR_ST_OFF_DROPPED]) == svc.cap.dropped);
    }
    check_wire_matches_direct();
    CHECK(g_last_chunks == 3u); /* 31 + 31 + 2 */
}

static uint16_t build_frame(uint8_t *out, uint8_t type, uint8_t seq,
                            const uint8_t *pl, uint16_t len)
{
    wpu_wr16(&out[WPU_OFF_LEN], len);
    out[WPU_OFF_MAGIC0] = WPU_MAGIC0;
    out[WPU_OFF_MAGIC1] = WPU_MAGIC1;
    out[WPU_OFF_VERSION] = WPU_ABI_WIRE_VERSION;
    out[WPU_OFF_TYPE] = type;
    out[WPU_OFF_SEQ] = seq;
    out[WPU_OFF_STATUS] = 0u;
    if (len != 0u) {
        memcpy(&out[WPU_HDR_LEN], pl, len);
    }
    wpu_wr16(&out[WPU_HDR_LEN + len],
             wpu_crc16(out, (size_t)WPU_HDR_LEN + len));
    return (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);
}

static void test_bounds_and_malformed(void)
{
    static const a2f_filter_t none = {0};
    uint8_t enc[WPU_TR_ARM_LEN];
    uint8_t pl[WPU_PAYLOAD_MAX];
    uint8_t rtype = 0u, st = 0u;
    uint16_t n = 0u;

    setup(1024u);
    wpu_trace_arm_encode(&none, enc);

    /* ARM payload shape and filter values. */
    CHECK(call_trace(WPU_TR_T_ARM, enc, WPU_TR_ARM_LEN - 1u, &st, NULL, NULL) ==
          0);
    CHECK(st == WPU_TRST_BAD_PAYLOAD);
    memcpy(pl, enc, sizeof(enc));
    pl[WPU_TR_ARM_OFF_IO_MODE] = 9u; /* A2F_IO_EXCLUDE_C0XX+1 */
    CHECK(call_trace(WPU_TR_T_ARM, pl, sizeof(enc), &st, g_drained, &n) == 0);
    CHECK(st == WPU_TRST_BAD_FILTER && n == 1u &&
          g_drained[0] == WPU_TR_FIELD_IO_MODE);
    memcpy(pl, enc, sizeof(enc));
    pl[WPU_TR_ARM_OFF_TRIG_MODE] = 9u;
    CHECK(call_trace(WPU_TR_T_ARM, pl, sizeof(enc), &st, g_drained, &n) == 0);
    CHECK(st == WPU_TRST_BAD_FILTER && n == 1u &&
          g_drained[0] == WPU_TR_FIELD_TRIG_MODE);
    memcpy(pl, enc, sizeof(enc));
    pl[WPU_TR_ARM_OFF_ADDR_EN] = 1u;
    wpu_wr16(&pl[WPU_TR_ARM_OFF_ADDR_LO], 0xC100u);
    wpu_wr16(&pl[WPU_TR_ARM_OFF_ADDR_HI], 0xC000u);
    CHECK(call_trace(WPU_TR_T_ARM, pl, sizeof(enc), &st, NULL, NULL) == 0);
    CHECK(st == WPU_TRST_BAD_PAYLOAD);
    CHECK(svc.armed == 0u && svc.arm_count == 0u);

    /* Empty commands reject trailing payloads. */
    CHECK(call_trace(WPU_TR_T_STATUS, enc, sizeof(enc), &st, NULL, NULL) == 0);
    CHECK(st == WPU_TRST_BAD_PAYLOAD);
    CHECK(call_trace(WPU_TR_T_RESET, enc, sizeof(enc), &st, NULL, NULL) == 0);
    CHECK(st == WPU_TRST_BAD_PAYLOAD);

    /* Drain bounds. */
    CHECK(call_trace(WPU_TR_T_DRAIN, enc, 4u, &st, NULL, NULL) == 0);
    CHECK(st == WPU_TRST_BAD_PAYLOAD);
    {
        uint8_t req[WPU_TR_DRAIN_REQ_LEN];
        wpu_wr32(req, 1u);
        req[4] = 0u;
        CHECK(call_trace(WPU_TR_T_DRAIN, req, sizeof(req), &st, g_drained,
                         &n) == 0);
        CHECK(st == WPU_TRST_BAD_INDEX && n == 4u && wpu_rd32(g_drained) == 1u);
        wpu_wr32(req, 0u);
        req[4] = (uint8_t)(WPU_TR_DRAIN_MAX_RECORDS + 1u);
        CHECK(call_trace(WPU_TR_T_DRAIN, req, sizeof(req), &st, g_drained,
                         &n) == 0);
        CHECK(st == WPU_TRST_BAD_CHUNK && n == 1u &&
              g_drained[0] == (uint8_t)(WPU_TR_DRAIN_MAX_RECORDS + 1u));
    }
    CHECK(svc.error_count >= 7u && svc.last_error == WPU_TRST_BAD_CHUNK);

    /* Raw frame corruption: CRC, version, length, type. */
    {
        uint8_t frame[WPU_FRAME_MAX];
        uint16_t total;

        uint8_t rseq = 0u;

        total = build_frame(frame, WPU_T_PING, 77u, NULL, 0u);
        wpu_ring_write(&rx_ring, frame, (uint16_t)(total - 1u));
        frame[total - 1u] ^= 0xFFu;
        wpu_ring_write(&rx_ring, &frame[total - 1u], 1u);
        pump();
        CHECK(get_resp(&rtype, &rseq, &st, pl, &n) == 0);
        CHECK(rtype == WPU_T_FAULT && st == WPU_ST_BAD_CRC);

        total = build_frame(frame, WPU_T_PING, 78u, NULL, 0u);
        frame[WPU_OFF_VERSION] = 0x02u;
        wpu_wr16(&frame[WPU_HDR_LEN],
                 wpu_crc16(frame, (size_t)WPU_HDR_LEN));
        wpu_ring_write(&rx_ring, frame, total);
        pump();
        CHECK(get_resp(&rtype, &rseq, &st, pl, &n) == 0);
        CHECK(rtype == WPU_T_FAULT && st == WPU_ST_BAD_VERSION);

        total = build_frame(frame, WPU_T_PING, 79u, NULL, 0u);
        wpu_wr16(&frame[WPU_OFF_LEN], 300u);
        wpu_wr16(&frame[WPU_HDR_LEN],
                 wpu_crc16(frame, (size_t)WPU_HDR_LEN));
        wpu_ring_write(&rx_ring, frame, total);
        pump();
        CHECK(get_resp(&rtype, &rseq, &st, pl, &n) == 0);
        CHECK(rtype == WPU_T_FAULT && st == WPU_ST_BAD_LEN);

        total = build_frame(frame, 0x2Fu, 80u, NULL, 0u);
        wpu_ring_write(&rx_ring, frame, total);
        pump();
        CHECK(get_resp(&rtype, &rseq, &st, pl, &n) == 0);
        CHECK(rtype == WPU_T_FAULT && st == WPU_ST_BAD_TYPE);

        /* Leading garbage is rescanned, not answered. */
        {
            uint32_t garbage_before = proto.garbage_bytes;
            wpu_ring_write(&rx_ring, (const uint8_t *)"XX", 2u);
            pump();
            CHECK(proto.garbage_bytes == garbage_before + 2u);
            CHECK(wpu_ring_count(&tx_ring) == 0u);
        }

        /* A truncated frame (payload complete, CRC missing) waits; the
         * next frame's leading bytes get consumed as its CRC and fault,
         * and the following well-formed frame is answered normally. */
        {
            static const uint8_t echo3[3] = {0x11u, 0x22u, 0x33u};
            uint16_t waitto;
            total = build_frame(frame, WPU_T_ECHO, 81u, echo3, 3u);
            waitto = (uint16_t)(WPU_HDR_LEN + 3u);
            wpu_ring_write(&rx_ring, frame, waitto);
            pump();
            CHECK(wpu_ring_count(&tx_ring) == 0u);
            total = build_frame(frame, WPU_T_PING, 82u, NULL, 0u);
            wpu_ring_write(&rx_ring, frame, total);
            pump();
            CHECK(get_resp(&rtype, &rseq, &st, pl, &n) == 0);
            CHECK(rtype == WPU_T_FAULT && st == WPU_ST_BAD_CRC);
            total = build_frame(frame, WPU_T_PING, 83u, NULL, 0u);
            wpu_ring_write(&rx_ring, frame, total);
            pump();
            CHECK(get_resp(&rtype, &rseq, &st, pl, &n) == 0);
            CHECK(rtype == WPU_T_PONG && st == WPU_ST_OK);
        }
    }

    /* TX overflow: a response that cannot fit is dropped whole. */
    {
        static uint8_t tiny_storage[64];
        wpu_ring_t tiny;

        uint8_t echo_pl[100];
        uint8_t frame[WPU_FRAME_MAX];
        uint16_t total;
        uint16_t i;

        memset(echo_pl, 0x5Au, sizeof(echo_pl));
        CHECK(wpu_ring_init(&tiny, tiny_storage, 64u) == 0);
        proto.tx_dropped = 0u;
        total = build_frame(frame, WPU_T_ECHO, 84u, echo_pl,
                            (uint16_t)sizeof(echo_pl));
        for (i = 0u; i < total; i++) {
            wpu_proto_feed(&proto, frame[i], &tiny);
        }
        CHECK(proto.tx_dropped == 1u);
        CHECK(wpu_ring_count(&tiny) == 0u);
    }
}

int main(void)
{
    test_constants();
    test_legacy_with_hook();
    test_wire_roundtrip();
    test_wire_filters();
    test_arm_reset_semantics();
    test_wrap_over_wire();
    test_bounds_and_malformed();

    printf("trace-wsp: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}

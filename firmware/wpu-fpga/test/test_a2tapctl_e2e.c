/*
 * test_a2tapctl_e2e.c — end-to-end 65C02 live-bus capture -> MMIO drain
 * -> .a2tr parity (A2-1872, GitHub #18 Phase 3).
 *
 * A hand-assembled 65C02 routine runs on the vendored cycle-stepped
 * vrEmu6502 core. The host bus routes $C0C0-$C0CF to the C MMIO register
 * model and offers EVERY bus cycle to the passive tap (the tap sees its
 * own window accesses, as on real hardware). The routine programs an
 * I/O-only or slot-only filter, arms the tap, runs a deterministic
 * workload, drains 12 records through $C0CE/$C0CF into $1000.., and
 * halts.
 *
 * The test then proves:
 *   1. guest-drained records == the host C model ring at the drain start
 *      (cycle/address/data/flags, bit-for-bit);
 *   2. the .a2tr built from the model snapshot and the .a2tr built from
 *      the guest-drained bytes are byte-identical and decode cleanly;
 *   3. --emit-mmio-vectors writes the register/sample/drain vectors that
 *      rtl/tb_a2fpga_tap_mmio.v replays for C-vs-RTL parity.
 */
#define VR_EMU_6502_STATIC
#include "vrEmu6502.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a2fpga_passive_tap.h"
#include "a2fpga_replay.h"
#include "a2fpga_tap_guest.h"
#include "a2fpga_tap_mmio.h"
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

#define E2E_CAPACITY 64u
#define E2E_DRAIN_RECORDS 16u
#define E2E_MAX_TICKS 8000u

static uint8_t g_mem[65536];
static a2f_mmio_t g_mmio;
static a2f_tap_record_t g_ring[E2E_CAPACITY];
static VrEmu6502 *g_cpu;
static uint16_t g_base = 0xC0C0u; /* slot 4 window */
static int g_halted;

/* Snapshot of the ring at the guest's drain-start write. */
typedef struct {
    a2f_event_t events[E2E_CAPACITY];
    a2f_tap_record_t recs[E2E_CAPACITY];
    size_t count;
    a2f_header_t hdr;
    int valid;
} snap_t;

static snap_t g_snap;

/* Guest-drained raw bytes (12 records x 8). */
static uint8_t g_guest_bytes[E2E_DRAIN_RECORDS * 8u];
static int g_drain_seen;

/* Vector log (register writes + sample strobes up to the drain start). */
typedef struct {
    uint8_t  kind; /* 'W' or 'S' */
    uint8_t  off, val;
    uint16_t addr;
    uint8_t  data, rw, io, dev, irq, res;
    uint32_t cycle;
} vec_ev_t;
static vec_ev_t g_vec[8192];
static size_t g_vec_len;
static int g_vec_on;
static uint32_t g_sample_cycle;

static void vec_log_w(uint8_t off, uint8_t val)
{
    if (!g_vec_on || g_vec_len >= sizeof(g_vec) / sizeof(g_vec[0])) {
        return;
    }
    memset(&g_vec[g_vec_len], 0, sizeof(g_vec[0]));
    g_vec[g_vec_len].kind = 'W';
    g_vec[g_vec_len].off = off;
    g_vec[g_vec_len].val = val;
    g_vec_len++;
}

static void vec_log_s(const a2f_tap_pins_t *p)
{
    if (!g_vec_on || g_vec_len >= sizeof(g_vec) / sizeof(g_vec[0])) {
        return;
    }
    memset(&g_vec[g_vec_len], 0, sizeof(g_vec[0]));
    g_vec[g_vec_len].kind = 'S';
    g_vec[g_vec_len].addr = p->addr;
    g_vec[g_vec_len].data = p->data;
    g_vec[g_vec_len].rw = p->rw_pin;
    g_vec[g_vec_len].io = p->ioselect;
    g_vec[g_vec_len].dev = p->devsel;
    g_vec[g_vec_len].irq = p->irq;
    g_vec[g_vec_len].res = p->res;
    g_vec[g_vec_len].cycle = g_sample_cycle;
    g_vec_len++;
}

static void sample_cycle(uint16_t addr, uint8_t data, int write)
{
    a2f_tap_pins_t p;
    memset(&p, 0, sizeof(p));
    p.addr = addr;
    p.data = data;
    p.rw_pin = write ? A2F_RW_PIN_WRITE : A2F_RW_PIN_READ;
    p.ioselect = (uint8_t)((addr >= 0xC000u && addr <= 0xCFFFu) ? 1 : 0);
    p.devsel = (uint8_t)((addr >= 0xC400u && addr <= 0xC4FFu) ? 1 : 0);
    (void)a2f_mmio_sample(&g_mmio, &p, 0u);
    g_sample_cycle++;
    vec_log_s(&p);
}

static void take_snapshot(void)
{
    size_t i;
    memset(&g_snap, 0, sizeof(g_snap));
    g_snap.count = a2f_tap_count(&g_mmio.tap);
    (void)a2f_tap_drain(&g_mmio.tap, g_snap.events, E2E_CAPACITY);
    for (i = 0; i < g_snap.count; i++) {
        (void)a2f_tap_get(&g_mmio.tap, i, &g_snap.recs[i]);
    }
    a2f_tap_header(&g_mmio.tap, &g_snap.hdr);
    g_snap.valid = 1;
}

static uint8_t e2e_read(uint16_t addr, bool isDbg)
{
    uint8_t v;

    if (isDbg) {
        return g_mem[addr];
    }
    if (addr >= g_base && addr < (uint16_t)(g_base + A2F_MMIO_WINDOW_SIZE)) {
        v = a2f_mmio_read(&g_mmio, (uint8_t)(addr - g_base));
    } else if ((addr & 0xFF00u) == 0xC000u) {
        v = (addr == 0xC000u) ? 0xB3u : 0x00u;
    } else {
        v = g_mem[addr];
    }
    sample_cycle(addr, v, 0);
    return v;
}

static void e2e_write(uint16_t addr, uint8_t val)
{
    sample_cycle(addr, val, 1);
    if (addr >= g_base && addr < (uint16_t)(g_base + A2F_MMIO_WINDOW_SIZE)) {
        uint8_t off = (uint8_t)(addr - g_base);
        if (off == A2F_MMIO_IDX && val >= A2F_MMIO_DRAIN_START &&
            !g_drain_seen) {
            /* The drain-start write itself was sampled above; log it,
             * snapshot the ring, then stop logging: the drain reads are
             * not part of the vector replay. */
            vec_log_w(off, val);
            take_snapshot();
            g_drain_seen = 1;
            g_vec_on = 0;
            a2f_mmio_write(&g_mmio, off, val);
            return;
        }
        vec_log_w(off, val);
        a2f_mmio_write(&g_mmio, off, val);
        return;
    }
    if ((addr & 0xF000u) != 0xC000u) {
        g_mem[addr] = val;
    }
    if (addr == 0x10FFu && val == 0xA5u) {
        g_halted = 1;
    }
}

/* ------------------------------------------------------------------ */
/* Guest program (body linked at $0306 after the 6-byte prologue)      */
/* ------------------------------------------------------------------ */

static size_t build_prog(uint8_t *body, int mode)
{
    size_t n = 0u;
    uint8_t req_mask = 0u, req_value = 0u, filt = 0u, slot = 4u;

    if (mode == 0) { /* io-only: required IOSEL */
        req_mask = A2F_FLAG_IOSEL;
        req_value = A2F_FLAG_IOSEL;
    } else if (mode == 1) { /* slot-only: $C080-$C0FF */
        filt = (uint8_t)((uint8_t)A2F_TAP_SLOT_IO << A2F_MMIO_FILT_SLOT_SHIFT) |
               A2F_MMIO_FILT_SLOT_ANY;
    }

#define EMIT(b) (body[n++] = (uint8_t)(b))
    EMIT(0xA9); EMIT(req_mask);          /* LDA #mask      */
    EMIT(0x8D); EMIT(0xC8); EMIT(0xC0);  /* STA $C0C8      */
    EMIT(0xA9); EMIT(req_value);         /* LDA #value     */
    EMIT(0x8D); EMIT(0xC9); EMIT(0xC0);  /* STA $C0C9      */
    EMIT(0xA9); EMIT(slot);              /* LDA #slot      */
    EMIT(0x8D); EMIT(0xC7); EMIT(0xC0);  /* STA $C0C7      */
    EMIT(0xA9); EMIT(filt);              /* LDA #filt      */
    EMIT(0x8D); EMIT(0xC6); EMIT(0xC0);  /* STA $C0C6      */
    EMIT(0xA9); EMIT(0x01);              /* LDA #1         */
    EMIT(0x8D); EMIT(0xC0); EMIT(0xC0);  /* STA $C0C0 ARM  */
    /* workload */
    EMIT(0xAD); EMIT(0x00); EMIT(0xC0);  /* LDA $C000      */
    EMIT(0xAD); EMIT(0xC0); EMIT(0xC0);  /* LDA $C0C0      */
    EMIT(0xAD); EMIT(0x00); EMIT(0xC1);  /* LDA $C100      */
    EMIT(0x8D); EMIT(0x30); EMIT(0xC0);  /* STA $C030      */
    EMIT(0xA9); EMIT(0x55);              /* LDA #$55       */
    EMIT(0x8D); EMIT(0x00); EMIT(0x20);  /* STA $2000      */
    EMIT(0xAD); EMIT(0x00); EMIT(0x20);  /* LDA $2000      */
    EMIT(0xA9); EMIT(0xAA);              /* LDA #$AA       */
    EMIT(0x8D); EMIT(0x10); EMIT(0x20);  /* STA $2010      */
    /* drain start: IDX = 0x80 */
    EMIT(0xA9); EMIT(0x80);              /* LDA #$80       */
    EMIT(0x8D); EMIT(0xCE); EMIT(0xC0);  /* STA $C0CE      */
    /* 16 records x 8 bytes into $1000..$107F */
    EMIT(0xA2); EMIT(0x00);              /* LDX #0         */
    EMIT(0xAD); EMIT(0xCF); EMIT(0xC0);  /* loop: LDA $C0CF */
    EMIT(0x9D); EMIT(0x00); EMIT(0x10);  /* STA $1000,X    */
    EMIT(0xE8);                          /* INX            */
    EMIT(0xE0); EMIT((uint8_t)(E2E_DRAIN_RECORDS * 8u)); /* CPX #128 */
    EMIT(0xD0); EMIT(0xF5);              /* BNE loop       */
    EMIT(0xA9); EMIT(0xA5);              /* LDA #$A5       */
    EMIT(0x8D); EMIT(0xFF); EMIT(0x10);  /* STA $10FF      */
    {
        uint16_t target = (uint16_t)(0x0306u + n); /* halt: JMP to this JMP */
        EMIT(0x4C); EMIT((uint8_t)(target & 0xFFu));
        EMIT((uint8_t)(target >> 8));
    }
#undef EMIT
    return n;
}

static void run_mode(int mode)
{
    uint8_t body[128];
    size_t body_len;
    uint32_t i;

    memset(g_mem, 0, sizeof(g_mem));
    memset(&g_snap, 0, sizeof(g_snap));
    memset(g_guest_bytes, 0, sizeof(g_guest_bytes));
    g_drain_seen = 0;
    g_halted = 0;
    g_sample_cycle = 0;
    g_vec_len = 0;
    g_vec_on = 1;
    (void)a2f_mmio_init(&g_mmio, g_ring, E2E_CAPACITY);

    body_len = build_prog(body, mode);
    g_cpu = vrEmu6502New(CPU_W65C02, e2e_read, e2e_write);
    vrEmu6502SetPC(g_cpu, vr6502_fixture_load(g_mem, 0x0300, body, body_len));
    for (i = 0; i < E2E_MAX_TICKS && !g_halted; i++) {
        vrEmu6502Tick(g_cpu);
    }
    vrEmu6502Destroy(g_cpu);
    g_cpu = NULL;

    CHECK(g_halted, "guest halted (sentinel)");
    CHECK(g_drain_seen, "guest reached the drain start");
    memcpy(g_guest_bytes, g_mem + 0x1000, sizeof(g_guest_bytes));
}

static void check_parity(const char *name)
{
    char msg[96];
    size_t i;
    uint8_t model_wire[A2F_HEADER_SIZE + E2E_CAPACITY * A2F_RECORD_SIZE];
    uint8_t guest_wire[A2F_HEADER_SIZE + E2E_CAPACITY * A2F_RECORD_SIZE];
    a2f_event_t guest_events[E2E_CAPACITY];
    a2f_header_t guest_hdr;
    size_t model_len = 0, guest_len = 0;
    a2f_check_result_t verdict;
    a2f_replay_stats_t stats;

    CHECK(g_snap.valid, "snapshot taken");
    snprintf(msg, sizeof(msg), "%s: snapshot has records", name);
    CHECK(g_snap.count > 0u, msg);

    /* 1. guest-drained bytes == snapshot records */
    for (i = 0; i < g_snap.count && i < E2E_DRAIN_RECORDS; i++) {
        uint8_t *b = g_guest_bytes + i * 8u;
        uint32_t cycle = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                         ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
        uint16_t addr = (uint16_t)(b[4] | ((uint16_t)b[5] << 8));
        snprintf(msg, sizeof(msg), "%s: guest rec %u cycle", name,
                 (unsigned)i);
        CHECK(cycle == g_snap.recs[i].cycle, msg);
        snprintf(msg, sizeof(msg), "%s: guest rec %u addr", name,
                 (unsigned)i);
        CHECK(addr == g_snap.recs[i].address, msg);
        snprintf(msg, sizeof(msg), "%s: guest rec %u data", name,
                 (unsigned)i);
        CHECK(b[6] == g_snap.recs[i].data, msg);
        snprintf(msg, sizeof(msg), "%s: guest rec %u flags", name,
                 (unsigned)i);
        CHECK(b[7] == g_snap.recs[i].flags, msg);
    }

    /* 2. model .a2tr vs guest-built .a2tr */
    CHECK(a2f_trace_encode(&g_snap.hdr, g_snap.events, g_snap.count,
                           model_wire, sizeof(model_wire), &model_len) == 0,
          "model encode");
    memcpy(&guest_hdr, &g_snap.hdr, sizeof(guest_hdr));
    guest_hdr.recorded = g_snap.count;
    guest_hdr.total_cycles = 0;
    for (i = 0; i < g_snap.count; i++) {
        uint8_t *b = g_guest_bytes + i * 8u;
        uint32_t cycle = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                         ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
        guest_events[i].delta_cycles =
            (i == 0u) ? g_snap.events[0].delta_cycles
                      : (uint32_t)(cycle - g_snap.recs[i - 1u].cycle);
        guest_events[i].address =
            (uint16_t)(b[4] | ((uint16_t)b[5] << 8));
        guest_events[i].data = b[6];
        guest_events[i].flags = b[7];
        guest_hdr.total_cycles += guest_events[i].delta_cycles;
    }
    CHECK(a2f_trace_encode(&guest_hdr, guest_events, g_snap.count, guest_wire,
                           sizeof(guest_wire), &guest_len) == 0,
          "guest encode");
    snprintf(msg, sizeof(msg), "%s: .a2tr byte-identical", name);
    CHECK(model_len == guest_len &&
              memcmp(model_wire, guest_wire, model_len) == 0,
          msg);

    /* 3. strict integrity + decode */
    verdict = a2f_trace_check(model_wire, model_len, NULL, &stats);
    snprintf(msg, sizeof(msg), "%s: .a2tr verdict ok", name);
    CHECK(verdict.code == A2F_CHECK_OK, msg);
    CHECK(stats.records == g_snap.count, "decoded record count");
}

static void emit_vectors(const char *path)
{
    FILE *f = fopen(path, "w");
    size_t i;

    CHECK(f != NULL, "vector file open");
    if (f == NULL) {
        return;
    }
    fprintf(f, "A2FPGA_TAP_MMIO_VECTORS 1\n");
    for (i = 0; i < g_vec_len; i++) {
        if (g_vec[i].kind == 'W') {
            fprintf(f, "W %u %u\n", (unsigned)g_vec[i].off,
                    (unsigned)g_vec[i].val);
        } else {
            fprintf(f, "S %u %u %u %u %u %u %u %u\n",
                    (unsigned)g_vec[i].cycle, (unsigned)g_vec[i].addr,
                    (unsigned)g_vec[i].data, (unsigned)g_vec[i].rw,
                    (unsigned)g_vec[i].io, (unsigned)g_vec[i].dev,
                    (unsigned)g_vec[i].irq, (unsigned)g_vec[i].res);
        }
    }
    fprintf(f, "D %u\n", (unsigned)g_snap.count);
    for (i = 0; i < g_snap.count; i++) {
        uint8_t b[8];
        unsigned k;
        b[0] = (uint8_t)(g_snap.recs[i].cycle & 0xFFu);
        b[1] = (uint8_t)((g_snap.recs[i].cycle >> 8) & 0xFFu);
        b[2] = (uint8_t)((g_snap.recs[i].cycle >> 16) & 0xFFu);
        b[3] = (uint8_t)((g_snap.recs[i].cycle >> 24) & 0xFFu);
        b[4] = (uint8_t)(g_snap.recs[i].address & 0xFFu);
        b[5] = (uint8_t)((g_snap.recs[i].address >> 8) & 0xFFu);
        b[6] = g_snap.recs[i].data;
        b[7] = g_snap.recs[i].flags;
        for (k = 0; k < 8u; k++) {
            fprintf(f, "B %u\n", (unsigned)b[k]);
        }
    }
    fclose(f);
}

static int write_file(const char *path, const uint8_t *buf, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return -1;
    }
    if (fwrite(buf, 1u, len, f) != len) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    const char *out_io = NULL;
    const char *out_slot = NULL;
    const char *vec_io = NULL;
    const char *vec_slot = NULL;
    int i;

    printf("test_a2tapctl_e2e: A2-1872 vrEmu6502 live-bus drain parity\n");
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out-io") == 0 && i + 1 < argc) {
            out_io = argv[++i];
        } else if (strcmp(argv[i], "--out-slot") == 0 && i + 1 < argc) {
            out_slot = argv[++i];
        } else if (strcmp(argv[i], "--emit-vectors-io") == 0 && i + 1 < argc) {
            vec_io = argv[++i];
        } else if (strcmp(argv[i], "--emit-vectors-slot") == 0 &&
                   i + 1 < argc) {
            vec_slot = argv[++i];
        } else {
            printf("unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    printf("-- io-only filter scenario\n");
    run_mode(0);
    check_parity("io");
    if (vec_io != NULL) {
        emit_vectors(vec_io);
    }
    if (out_io != NULL) {
        uint8_t wire[A2F_HEADER_SIZE + E2E_CAPACITY * A2F_RECORD_SIZE];
        size_t len = 0;
        (void)a2f_trace_encode(&g_snap.hdr, g_snap.events, g_snap.count, wire,
                               sizeof(wire), &len);
        CHECK(write_file(out_io, wire, len) == 0, "write io .a2tr");
    }

    printf("-- slot-only filter scenario\n");
    run_mode(1);
    check_parity("slot");
    if (vec_slot != NULL) {
        emit_vectors(vec_slot);
    }
    if (out_slot != NULL) {
        uint8_t wire[A2F_HEADER_SIZE + E2E_CAPACITY * A2F_RECORD_SIZE];
        size_t len = 0;
        (void)a2f_trace_encode(&g_snap.hdr, g_snap.events, g_snap.count, wire,
                               sizeof(wire), &len);
        CHECK(write_file(out_slot, wire, len) == 0, "write slot .a2tr");
    }

    printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

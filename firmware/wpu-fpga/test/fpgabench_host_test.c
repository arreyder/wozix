/*
 * HOST unit + differential tests for /bin/fpgabench (A2-1674).
 *
 * The tool's whole logic lives in apps/maux/fpgabench_core.h; this test
 * includes that header and drives it through the same transport shape the
 * guest uses, wrapping the executable bulkio + reducer models (card
 * present) or answering 0 in the slot-4 window (card absent).  It checks:
 *
 *   - the command-line parser and every documented flag/error;
 *   - the card-facts probe (presence, caps, lane count);
 *   - the BulkIO and reducer self-checks against pure-C references at the
 *     edge sizes 0/1/15/256/4096;
 *   - the offload-vs-65C02 differential (bit for bit) with the card
 *     present, absent, WOZIX_NO_OFFLOAD=1, WOZIX_OFFLOAD=0 and --no-offload;
 *   - the SDK argument/error paths;
 *   - replay determinism (two identical runs).
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_sdk.h"
#include "a2fpga_bulkio.h"
#include "a2fpga_reducer.h"

#include "fpgabench_core.h"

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
/* Harness (same shape as test_a2fpga_sdk.c)                           */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t main_ram[65536];
    uint8_t aux_ram[65536];
    uint8_t lc1[0x1000];
    uint8_t lc2[0x1000];
    uint8_t ramrd;
    uint8_t ramwrt;
    uint8_t store80;
    uint8_t lc_bank2;
    int no_card;
    const char *env_no;
    const char *env_off;
    uint32_t hw_runs;
    a2f_bulkio_t b;
    a2f_reducer_t r;
    a2f_bulkio_bus_t bus;
} hw_t;

static hw_t H;
static a2f_sdk_t SDKS;
static a2f_sdk_io_t SDKI;

static uint8_t model_read(void *ctx, uint16_t addr)
{
    hw_t *h = (hw_t *)ctx;
    if (addr >= A2F_BULKIO_BASE && addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        uint8_t off = (uint8_t)(addr - A2F_BULKIO_BASE);
        uint8_t v = 0u;
        if (off >= A2F_RDC_EXT_IDX) {
            a2f_reducer_port_read(&h->r, off, &v);
        } else {
            a2f_bulkio_read(&h->b, off, &v);
        }
        return v;
    }
    if (addr == A2F_BULKIO_SW_RDRAMRD) {
        return (uint8_t)(h->ramrd ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RDRAMWRT) {
        return (uint8_t)(h->ramwrt ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RD80STORE) {
        return (uint8_t)(h->store80 ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RDLCBNK2) {
        return (uint8_t)(h->lc_bank2 ? 0x80u : 0u);
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        return 0u;
    }
    if (addr >= 0xD000u && addr <= 0xDFFFu) {
        return h->lc_bank2 ? h->lc2[addr - 0xD000u] : h->lc1[addr - 0xD000u];
    }
    return h->ramrd ? h->aux_ram[addr] : h->main_ram[addr];
}

static void model_write(void *ctx, uint16_t addr, uint8_t v)
{
    hw_t *h = (hw_t *)ctx;
    if (addr >= A2F_BULKIO_BASE && addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        uint8_t off = (uint8_t)(addr - A2F_BULKIO_BASE);
        if (off >= A2F_RDC_EXT_IDX) {
            a2f_reducer_port_write(&h->r, off, v);
        } else {
            a2f_bulkio_write(&h->b, off, v);
        }
        return;
    }
    if (addr == A2F_BULKIO_SW_80STORE_OFF) {
        h->store80 = 0u;
        return;
    }
    if (addr == A2F_BULKIO_SW_80STORE_ON) {
        h->store80 = 1u;
        return;
    }
    if (addr == A2F_BULKIO_SW_RAMRD_OFF || addr == A2F_BULKIO_SW_RAMRD_ON) {
        h->ramrd = (uint8_t)(addr == A2F_BULKIO_SW_RAMRD_ON);
        return;
    }
    if (addr == A2F_BULKIO_SW_RAMWRT_OFF || addr == A2F_BULKIO_SW_RAMWRT_ON) {
        h->ramwrt = (uint8_t)(addr == A2F_BULKIO_SW_RAMWRT_ON);
        return;
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        return;
    }
    if (addr >= 0xD000u && addr <= 0xDFFFu) {
        if (h->lc_bank2) {
            h->lc2[addr - 0xD000u] = v;
        } else {
            h->lc1[addr - 0xD000u] = v;
        }
        return;
    }
    if (h->ramwrt) {
        h->aux_ram[addr] = v;
    } else {
        h->main_ram[addr] = v;
    }
}

static void advance_engines(hw_t *h)
{
    if ((h->b.status & A2F_BULK_ST_BUSY) != 0u) {
        a2f_bulkio_run(&h->b);
        h->hw_runs++;
    }
    if (a2f_reducer_busy(&h->r)) {
        a2f_reducer_run(&h->r);
        h->hw_runs++;
    }
}

static uint8_t sdk_read(void *ctx, uint16_t addr)
{
    hw_t *h = (hw_t *)ctx;
    if (h->no_card && addr >= A2F_BULKIO_BASE &&
        addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        return 0u;
    }
    {
        uint8_t v = model_read(ctx, addr);
        advance_engines(h);
        return v;
    }
}

static void sdk_write(void *ctx, uint16_t addr, uint8_t v)
{
    hw_t *h = (hw_t *)ctx;
    if (h->no_card && addr >= A2F_BULKIO_BASE &&
        addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        return;
    }
    model_write(ctx, addr, v);
    advance_engines(h);
}

static const char *sdk_getenv(void *ctx, const char *name)
{
    hw_t *h = (hw_t *)ctx;
    if (strcmp(name, "WOZIX_NO_OFFLOAD") == 0) {
        return h->env_no;
    }
    if (strcmp(name, "WOZIX_OFFLOAD") == 0) {
        return h->env_off;
    }
    return NULL;
}

static uint8_t pat_of(uint32_t i)
{
    return (uint8_t)(0x5Au + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
}

static void hw_reset(void)
{
    uint32_t i;
    memset(&H, 0, sizeof(H));
    for (i = 0u; i < 65536u; i++) {
        H.main_ram[i] = pat_of(i);
        H.aux_ram[i] = (uint8_t)(pat_of(i) ^ 0xA5u);
    }
    for (i = 0u; i < 0x1000u; i++) {
        H.lc1[i] = (uint8_t)(pat_of(i) | 0x01u);
    }
    H.bus.ctx = &H;
    H.bus.read = model_read;
    H.bus.write = model_write;
    CHECK(a2f_bulkio_init(&H.b, &H.bus) == 0, "bulkio model init");
    CHECK(a2f_reducer_init(&H.r, &H.bus) == 0, "reducer model init");
    SDKI.ctx = &H;
    SDKI.read = sdk_read;
    SDKI.write = sdk_write;
    SDKI.getenv = sdk_getenv;
    CHECK(a2f_sdk_init(&SDKS, &SDKI) == 0, "sdk init");
}

/* ------------------------------------------------------------------ */
/* Core suites                                                         */
/* ------------------------------------------------------------------ */

static const uint16_t EDGE_SIZES[] = { 0u, 1u, 15u, 256u, 4096u };
#define N_EDGE (sizeof(EDGE_SIZES) / sizeof(EDGE_SIZES[0]))

static void run_reduce_sizes(uint16_t base)
{
    size_t k;
    for (k = 0u; k < N_EDGE; k++) {
        fb_result_t r;
        fb_reset(&r);
        fb_check_reduce(&SDKS, base, EDGE_SIZES[k], &r, 0);
        CHECK(!r.failed, "reduce self-check failed at an edge size");
        CHECK(r.checks > 0u, "reduce self-check ran");
    }
}

static void test_core_present(void)
{
    uint16_t base = 0x4000u;
    fb_result_t r;
    uint32_t runs_before;

    hw_reset();
    CHECK(SDKS.bulkio_present == 1u && SDKS.reducer_present == 1u,
          "card present probes present");

    /* BulkIO self-check + the hardware path really ran */
    runs_before = H.hw_runs;
    fb_reset(&r);
    fb_check_bulkio(&SDKS, base, &r, 0);
    CHECK(!r.failed, "bulkio self-check passes with the card present");
    CHECK(H.hw_runs > runs_before, "bulkio exercised the model engine");

    /* reducer self-check at every edge size */
    run_reduce_sizes(base);

    /* differential offload vs 65C02 */
    runs_before = H.hw_runs;
    fb_reset(&r);
    fb_check_verify(&SDKS, base, 256u, &r, 0);
    CHECK(!r.failed, "differential verify passes with the card present");
    CHECK(H.hw_runs > runs_before, "differential verify ran the hardware path");

    /* a large-window differential */
    fb_reset(&r);
    fb_check_verify(&SDKS, base, 4096u, &r, 0);
    CHECK(!r.failed, "differential verify passes at 4096 B");

    /* A2-1688: dual-lane CRC32+ADLER32 self-check */
    fb_reset(&r);
    fb_check_dual(&SDKS, base, 256u, &r, 0);
    CHECK(!r.failed, "dual-lane self-check passes with the card present");

    /* argument / error handling */
    fb_reset(&r);
    fb_check_errors(&SDKS, base, &r);
    CHECK(!r.failed, "SDK error paths behave");
}

static void test_core_absent(void)
{
    uint16_t base = 0x4000u;
    fb_result_t r;

    hw_reset();
    H.no_card = 1;
    CHECK(a2f_sdk_init(&SDKS, &SDKI) == 0, "re-init absent");
    CHECK(SDKS.bulkio_present == 0u && SDKS.reducer_present == 0u,
          "absent card probes absent");
    fb_reset(&r);
    fb_check_verify(&SDKS, base, 256u, &r, 0);
    CHECK(!r.failed, "software-only verify passes");
    fb_reset(&r);
    fb_check_dual(&SDKS, base, 256u, &r, 0);
    CHECK(!r.failed, "software-only dual-lane self-check passes");
    run_reduce_sizes(base);
}

static void test_env_override(void)
{
    uint16_t base = 0x4000u;
    fb_result_t r;

    hw_reset();
    H.env_no = "1";
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(SDKS.offload_disabled == 1u, "WOZIX_NO_OFFLOAD=1 disables");
    fb_reset(&r);
    fb_check_verify(&SDKS, base, 256u, &r, 0);
    CHECK(!r.failed, "NO_OFFLOAD differential passes");

    hw_reset();
    H.env_off = "0";
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(SDKS.offload_disabled == 1u, "WOZIX_OFFLOAD=0 disables");
    fb_reset(&r);
    fb_check_verify(&SDKS, base, 256u, &r, 0);
    CHECK(!r.failed, "OFFLOAD=0 differential passes");

    /* --no-offload is the same switch, applied by the tool */
    hw_reset();
    a2f_sdk_init(&SDKS, &SDKI);
    SDKS.offload_disabled = 1u;
    fb_reset(&r);
    fb_check_verify(&SDKS, base, 256u, &r, 0);
    CHECK(!r.failed, "--no-offload differential passes");
}

static void test_lanes(void)
{
    uint16_t base = 0x4000u;
    fb_result_t r;
    fb_status_t st;
    static const uint8_t lane_sets[3] = { 1u, 2u, 4u };
    size_t k;

    for (k = 0u; k < 3u; k++) {
        hw_reset();
        CHECK(a2f_sdk_set_lanes(&SDKS, fb_lanes_code(lane_sets[k])) == 0,
              "set_lanes accepts 1/2/4");
        fb_reset(&r);
        fb_check_reduce(&SDKS, base, 256u, &r, 0);
        CHECK(!r.failed, "reduce passes at every lane count");
        fb_reset(&r);
        fb_check_verify(&SDKS, base, 256u, &r, 0);
        CHECK(!r.failed, "verify passes at every lane count");
        fb_status_of(&SDKS, &st);
        CHECK(st.lanes == lane_sets[k], "status reports the configured lanes");
    }
    CHECK(a2f_sdk_set_lanes(&SDKS, 3u) == -1, "set_lanes rejects 3");
    CHECK(a2f_sdk_set_lanes(&SDKS, A2F_RDC_LANES_4) == 0, "set_lanes restores 4");
}

static void test_cli(void)
{
    fb_args_t a;

    {
        char *av[] = { (char *)"fpgabench", (char *)"-h", 0 };
        CHECK(fb_parse_args(2, av, &a) == 0 && a.cmd == FB_CMD_HELP,
              "-h is help");
    }
    {
        char *av[] = { (char *)"fpgabench", (char *)"--help", 0 };
        CHECK(fb_parse_args(2, av, &a) == 0 && a.cmd == FB_CMD_HELP,
              "--help is help");
    }
    {
        char *av[] = { (char *)"fpgabench", (char *)"--status", 0 };
        CHECK(fb_parse_args(2, av, &a) == 0 && a.cmd == FB_CMD_STATUS,
              "--status parses");
    }
    {
        char *av[] = { (char *)"fpgabench", (char *)"--verify",
                       (char *)"--no-offload", (char *)"--lanes", (char *)"4", 0 };
        CHECK(fb_parse_args(5, av, &a) == 0 && a.cmd == FB_CMD_VERIFY &&
              a.no_offload == 1 && a.lanes == 4u, "--verify --no-offload --lanes 4");
    }
    {
        char *av[] = { (char *)"fpgabench", (char *)"--lanes", (char *)"3", 0 };
        CHECK(fb_parse_args(3, av, &a) == -1 && a.ok == 0, "--lanes 3 rejected");
    }
    {
        char *av[] = { (char *)"fpgabench", (char *)"--lanes", 0 };
        CHECK(fb_parse_args(2, av, &a) == -1, "--lanes without a value rejected");
    }
    {
        char *av[] = { (char *)"fpgabench", (char *)"--bogus", 0 };
        CHECK(fb_parse_args(2, av, &a) == -1, "unknown option rejected");
    }
    {
        char *av[] = { (char *)"fpgabench", (char *)"--reduce", 0 };
        CHECK(fb_parse_args(2, av, &a) == 0 && a.cmd == FB_CMD_REDUCE,
              "--reduce parses");
    }
    {
        char *av[] = { (char *)"fpgabench", (char *)"--bulkio", 0 };
        CHECK(fb_parse_args(2, av, &a) == 0 && a.cmd == FB_CMD_BULKIO,
              "--bulkio parses");
    }
}

static void test_replay(void)
{
    uint16_t base = 0x4000u;
    fb_result_t a, b;

    hw_reset();
    fb_reset(&a);
    fb_check_verify(&SDKS, base, 256u, &a, 0);
    fb_reset(&b);
    fb_check_verify(&SDKS, base, 256u, &b, 0);
    CHECK(a.checks == b.checks && a.mismatches == b.mismatches &&
          a.errors == b.errors, "verify replays identically");
    CHECK(a.failed == 0u, "verify is clean");
}

int main(void)
{
    test_cli();
    test_core_present();
    test_core_absent();
    test_env_override();
    test_lanes();
    test_replay();

    printf("fpgabench: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
    }
    return failures == 0 ? 0 : 1;
}

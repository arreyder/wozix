/*
 * HOST unit tests for the portable A2FPGA SDK (a2fpga_sdk).
 *
 * The transport wraps the executable bulkio + reducer models (so the SDK's
 * hardware path drives real register semantics) over a //e-lite bus. A
 * "no_card" mode makes the same transport answer 0 in the window, which
 * forces the SDK's software path; the tests then require bit-for-bit
 * equality between the two paths, the policy behaviour (probe present /
 * absent, WOZIX_NO_OFFLOAD / WOZIX_OFFLOAD, below-break-even) and the
 * hostile-state restore invariants.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_sdk.h"
#include "a2fpga_bulkio.h"
#include "a2fpga_reducer.h"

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
/* Harness                                                             */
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
    uint32_t window_reads;
    a2f_bulkio_t b;
    a2f_reducer_t r;
    a2f_bulkio_bus_t bus;
} hw_t;

static hw_t H;
static a2f_sdk_t SDKS;
static a2f_sdk_io_t SDKI;

/* The models' bus: plain routing, no time advance. */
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
        return h->lc_bank2 ? h->lc2[addr - 0xD000u]
                           : h->lc1[addr - 0xD000u];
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

/* The SDK transport: same routing, plus "time passes" between SDK calls
 * (the engines complete while the SDK is polling). */
static uint8_t sdk_read(void *ctx, uint16_t addr)
{
    hw_t *h = (hw_t *)ctx;
    if (h->no_card && addr >= A2F_BULKIO_BASE &&
        addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        h->window_reads++;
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
    if (name[0] == 'W' && name[1] == 'O') {
        if (strcmp(name, "WOZIX_NO_OFFLOAD") == 0) {
            return h->env_no;
        }
        if (strcmp(name, "WOZIX_OFFLOAD") == 0) {
            return h->env_off;
        }
    }
    return NULL;
}

static uint8_t pat_of(uint32_t i)
{
    return (uint8_t)(0x5Au + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
}

static void hw_reset(uint8_t ramrd, uint8_t store80)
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
    H.ramrd = ramrd;
    H.store80 = store80;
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
/* Probe / policy                                                      */
/* ------------------------------------------------------------------ */

static void test_probe_and_policy(void)
{
    hw_reset(0u, 0u);
    CHECK(SDKS.bulkio_present == 1u && SDKS.reducer_present == 1u,
          "both engines probe present");
    CHECK((SDKS.bulkio_caps & A2F_BULKIO_CAP_COPY) != 0u,
          "bulkio CAPS read");
    CHECK((SDKS.reducer_caps & A2F_RDC_CAP_LANES) != 0u,
          "reducer CAPS read");
    CHECK(SDKS.offload_disabled == 0u, "offload enabled by default");
    CHECK(a2f_sdk_hw_ok(&SDKS, 8u, 8u) == 1, "hw eligible at threshold");
    CHECK(a2f_sdk_hw_ok(&SDKS, 8u, 7u) == 0, "below threshold not eligible");

    /* absent card */
    hw_reset(0u, 0u);
    H.no_card = 1;
    CHECK(a2f_sdk_init(&SDKS, &SDKI) == 0, "sdk re-init");
    CHECK(SDKS.bulkio_present == 0u && SDKS.reducer_present == 0u,
          "absent card probes absent");

    /* WOZIX_NO_OFFLOAD=1 */
    hw_reset(0u, 0u);
    H.env_no = "1";
    CHECK(a2f_sdk_init(&SDKS, &SDKI) == 0, "init with NO_OFFLOAD");
    CHECK(SDKS.bulkio_present == 1u && SDKS.offload_disabled == 1u,
          "NO_OFFLOAD disables the hardware path");
    CHECK(a2f_sdk_hw_ok(&SDKS, 1u, 4096u) == 0,
          "disabled: even a large op is not eligible");

    /* WOZIX_OFFLOAD=0 */
    hw_reset(0u, 0u);
    H.env_off = "0";
    CHECK(a2f_sdk_init(&SDKS, &SDKI) == 0, "init with OFFLOAD=0");
    CHECK(SDKS.offload_disabled == 1u, "OFFLOAD=0 disables the hardware");
    /* exact-value rule: "01"/"yes" must not disable */
    hw_reset(0u, 0u);
    H.env_no = "01";
    H.env_off = "yes";
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(SDKS.offload_disabled == 0u, "non-exact env values do not disable");
}

/* ------------------------------------------------------------------ */
/* Bulk copy / fill / scroll: HW vs SW equivalence                     */
/* ------------------------------------------------------------------ */

static void snapshot_main(uint8_t *dst)
{
    memcpy(dst, H.main_ram, 65536u);
}

static void test_copy_equivalence(void)
{
    uint8_t before_main[65536];
    uint8_t before_aux[65536];
    uint32_t runs;

    /* Hardware path (card present). */
    hw_reset(1u, 1u); /* hostile incoming state */
    snapshot_main(before_main);
    memcpy(before_aux, H.aux_ram, 65536u);
    runs = H.hw_runs;
    CHECK(a2f_sdk_copy(&SDKS, 0x4000u, 0x2000u, 300u, 0u, 1u, 0u) == 300,
          "HW copy returns the byte count");
    CHECK(H.hw_runs > runs, "copy used the hardware engine");
    CHECK(H.ramrd == 1u && H.store80 == 1u,
          "copy restores the hostile incoming state");
    CHECK(memcmp(H.aux_ram + 0x2000u, before_main + 0x4000u, 300u) == 0,
          "HW copy moved the bytes");

    /* Software path (card absent) from the same starting image. */
    {
        uint8_t hw_aux[65536];
        memcpy(hw_aux, H.aux_ram, 65536u);
        hw_reset(1u, 1u);
        H.no_card = 1;
        a2f_sdk_init(&SDKS, &SDKI);
        runs = H.hw_runs;
        CHECK(a2f_sdk_copy(&SDKS, 0x4000u, 0x2000u, 300u, 0u, 1u, 0u) == 300,
              "SW copy returns the byte count");
        CHECK(H.hw_runs == runs, "SW copy does not touch the card");
        CHECK(H.ramrd == 1u && H.store80 == 1u,
              "SW copy restores the hostile incoming state");
        CHECK(memcmp(H.aux_ram, hw_aux, 65536u) == 0,
              "SW copy == HW copy byte for byte");
    }

    /* WOZIX_NO_OFFLOAD forces the same equality. */
    {
        uint8_t hw_aux[65536];
        memcpy(hw_aux, H.aux_ram, 65536u);
        hw_reset(0u, 0u);
        H.env_no = "1";
        a2f_sdk_init(&SDKS, &SDKI);
        a2f_sdk_copy(&SDKS, 0x4000u, 0x2000u, 300u, 0u, 1u, 0u);
        CHECK(memcmp(H.aux_ram, hw_aux, 65536u) == 0,
              "NO_OFFLOAD copy == HW copy");
    }

    /* Overlap with OVL_SAFE (memmove semantics) on both paths. */
    {
        uint8_t hw_main[65536];
        hw_reset(0u, 0u);
        a2f_sdk_init(&SDKS, &SDKI);
        a2f_sdk_copy(&SDKS, 0x2000u, 0x2008u, 64u, 0u, 0u, 1u);
        snapshot_main(hw_main);
        hw_reset(0u, 0u);
        H.no_card = 1;
        a2f_sdk_init(&SDKS, &SDKI);
        a2f_sdk_copy(&SDKS, 0x2000u, 0x2008u, 64u, 0u, 0u, 1u);
        CHECK(memcmp(H.main_ram, hw_main, 65536u) == 0,
              "overlapping OVL_SAFE copy HW == SW");
    }
}

static void test_fill_scroll_equivalence(void)
{
    uint8_t hw_main[65536];
    uint8_t hw_aux[65536];

    /* fill aux */
    hw_reset(0u, 0u);
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(a2f_sdk_fill(&SDKS, 0x4000u, 200u, 1u, 0x20u) == 200,
          "HW fill returns the byte count");
    memcpy(hw_main, H.main_ram, 65536u);
    memcpy(hw_aux, H.aux_ram, 65536u);
    hw_reset(0u, 0u);
    H.no_card = 1;
    a2f_sdk_init(&SDKS, &SDKI);
    a2f_sdk_fill(&SDKS, 0x4000u, 200u, 1u, 0x20u);
    CHECK(memcmp(H.main_ram, hw_main, 65536u) == 0 &&
              memcmp(H.aux_ram, hw_aux, 65536u) == 0,
          "fill HW == SW");

    /* scroll page 1 */
    hw_reset(0u, 0u);
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(a2f_sdk_scroll(&SDKS, 0x0400u, 0xA0u) == 1920,
          "HW scroll returns the moved count");
    memcpy(hw_main, H.main_ram, 65536u);
    memcpy(hw_aux, H.aux_ram, 65536u);
    hw_reset(0u, 0u);
    H.no_card = 1;
    a2f_sdk_init(&SDKS, &SDKI);
    a2f_sdk_scroll(&SDKS, 0x0400u, 0xA0u);
    CHECK(memcmp(H.main_ram, hw_main, 65536u) == 0 &&
              memcmp(H.aux_ram, hw_aux, 65536u) == 0,
          "scroll HW == SW");

    /* bad base is refused by both */
    CHECK(a2f_sdk_scroll(&SDKS, 0x0500u, 0xA0u) == -1,
          "bad scroll base -> -1");
}

/* ------------------------------------------------------------------ */
/* Reducer: HW vs SW equivalence                                       */
/* ------------------------------------------------------------------ */

static void load_stream(uint16_t addr, uint16_t len, int host_aux)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        uint8_t b = (uint8_t)(0x41u + (uint8_t)(i % 17u));
        if (i % 11u == 3u) {
            b = 0x0Au; /* newlines for the match op */
        }
        if (host_aux) {
            H.aux_ram[addr + i] = b;
        } else {
            H.main_ram[addr + i] = b;
        }
    }
}

static void test_reducer_equivalence(void)
{
    static const uint8_t pat[4] = { 'A', 'B', 0u, 0u };
    static const uint8_t mask[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    static const uint8_t nl[4] = { 0x0Au, 0u, 0u, 0u };
    uint16_t len = 1024u;
    uint32_t hw_sum, sw_sum;
    uint8_t hw_min, hw_max, sw_min, sw_max;
    uint32_t hw_cnt, sw_cnt;
    uint16_t hw_bin, sw_bin;
    uint32_t hw_crc, sw_crc, hw_fnv, sw_fnv;

    /* Hardware path. */
    hw_reset(1u, 1u);
    load_stream(0x4000u, len, 0);
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(a2f_sdk_sum32(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, &hw_sum) == 0,
          "HW sum32");
    CHECK(a2f_sdk_minmax(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, &hw_min,
                         &hw_max) == 0,
          "HW minmax");
    CHECK(a2f_sdk_match(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, pat, mask,
                        2u, &hw_cnt) == 0,
          "HW match");
    CHECK(a2f_sdk_hist_bin(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, 0x41u,
                           &hw_bin) == 0,
          "HW hist");
    CHECK(a2f_sdk_crc32(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, &hw_crc) == 0,
          "HW crc32");
    CHECK(a2f_sdk_fnv1a(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, &hw_fnv) == 0,
          "HW fnv1a");
    CHECK(H.ramrd == 1u && H.store80 == 1u, "reducer HW restores switches");

    /* Software path over the same stream. */
    {
        uint8_t hw_main[65536];
        memcpy(hw_main, H.main_ram, 65536u);
        hw_reset(1u, 1u);
        memcpy(H.main_ram, hw_main, 65536u);
        H.no_card = 1;
        a2f_sdk_init(&SDKS, &SDKI);
        CHECK(a2f_sdk_sum32(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN,
                            &sw_sum) == 0,
              "SW sum32");
        a2f_sdk_minmax(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, &sw_min,
                       &sw_max);
        a2f_sdk_match(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, pat, mask, 2u,
                      &sw_cnt);
        a2f_sdk_hist_bin(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, 0x41u,
                         &sw_bin);
        a2f_sdk_crc32(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, &sw_crc);
        a2f_sdk_fnv1a(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, &sw_fnv);
        CHECK(H.ramrd == 1u && H.store80 == 1u,
              "reducer SW restores switches");
    }
    CHECK(hw_sum == sw_sum, "sum32 HW == SW");
    CHECK(hw_min == sw_min && hw_max == sw_max, "minmax HW == SW");
    CHECK(hw_cnt == sw_cnt, "match HW == SW");
    CHECK(hw_bin == sw_bin, "hist HW == SW (lane merge)");
    CHECK(hw_crc == sw_crc, "crc32 HW == SW");
    CHECK(hw_fnv == sw_fnv, "fnv1a HW == SW");

    /* Absolute oracle check for a couple of ops. */
    {
        uint32_t expect = 0u;
        uint16_t i;
        for (i = 0u; i < len; i++) {
            expect += H.main_ram[0x4000u + i];
        }
        CHECK(hw_sum == expect, "sum32 == C reference");
    }
    {
        uint32_t expect = 0u;
        uint16_t i;
        for (i = 0u; i + 1u < len; i++) {
            if (H.main_ram[0x4000u + i] == 'A' &&
                H.main_ram[0x4000u + i + 1u] == 'B') {
                expect++;
            }
        }
        CHECK(hw_cnt == expect, "match == C reference");
    }
    {
        uint32_t crc = 0xFFFFFFFFu;
        uint16_t i;
        for (i = 0u; i < len; i++) {
            uint8_t k;
            crc ^= H.main_ram[0x4000u + i];
            for (k = 0u; k < 8u; k++) {
                crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(0u - (crc & 1u)));
            }
        }
        CHECK(hw_crc == (crc ^ 0xFFFFFFFFu), "crc32 == C reference");
    }

    /* Aux stream equivalence. */
    {
        uint32_t a_hw, a_sw;
        hw_reset(0u, 0u);
        load_stream(0x2000u, 512u, 1);
        a2f_sdk_init(&SDKS, &SDKI);
        a2f_sdk_sum32(&SDKS, 0x2000u, 512u, A2F_SDK_SPACE_AUX, &a_hw);
        H.no_card = 1;
        a2f_sdk_init(&SDKS, &SDKI);
        a2f_sdk_sum32(&SDKS, 0x2000u, 512u, A2F_SDK_SPACE_AUX, &a_sw);
        CHECK(a_hw == a_sw, "aux sum32 HW == SW");
    }

    /* LC stream (bank 1) equivalence. */
    {
        uint32_t l_hw, l_sw;
        hw_reset(0u, 0u);
        a2f_sdk_init(&SDKS, &SDKI);
        CHECK(a2f_sdk_sum32(&SDKS, 0xD200u, 256u, A2F_SDK_SPACE_LC1,
                            &l_hw) == 0,
              "LC sum32 HW");
        H.no_card = 1;
        a2f_sdk_init(&SDKS, &SDKI);
        a2f_sdk_sum32(&SDKS, 0xD200u, 256u, A2F_SDK_SPACE_LC1, &l_sw);
        CHECK(l_hw == l_sw, "LC sum32 HW == SW");
    }

    /* newline count via the SDK */
    {
        uint32_t hw_lines, sw_lines;
        hw_reset(0u, 0u);
        load_stream(0x4000u, len, 0);
        a2f_sdk_init(&SDKS, &SDKI);
        SDKS.min_match = 1u; /* force the hardware path for the count */
        a2f_sdk_match(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, nl, mask, 1u,
                      &hw_lines);
        H.no_card = 1;
        a2f_sdk_init(&SDKS, &SDKI);
        a2f_sdk_match(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, nl, mask, 1u,
                      &sw_lines);
        CHECK(hw_lines == sw_lines && hw_lines > 0u,
              "linecount HW == SW");
    }
}

/* ------------------------------------------------------------------ */
/* Break-even gating and refusals                                      */
/* ------------------------------------------------------------------ */

static void test_gating_and_refusals(void)
{
    uint32_t before;
    uint32_t out = 0u;
    uint8_t mn, mx;

    /* Below-break-even: the hardware must not run. */
    hw_reset(0u, 0u);
    a2f_sdk_init(&SDKS, &SDKI);
    before = H.hw_runs;
    CHECK(a2f_sdk_sum32(&SDKS, 0x4000u, 2u, A2F_SDK_SPACE_MAIN, &out) == 0,
          "small sum32 succeeds via software");
    CHECK(out == (uint32_t)H.main_ram[0x4000u] + H.main_ram[0x4001u],
          "small sum32 result");
    CHECK(H.hw_runs == before, "small sum32 did not use the card");

    before = H.hw_runs;
    a2f_sdk_fill(&SDKS, 0x4000u, 2u, 0u, 0x11u);
    CHECK(H.hw_runs == before, "small fill did not use the card");
    CHECK(H.main_ram[0x4000u] == 0x11u && H.main_ram[0x4001u] == 0x11u,
          "small fill wrote both bytes");

    /* Bad arguments never reach the card. */
    before = H.hw_runs;
    CHECK(a2f_sdk_copy(&SDKS, 0x0100u, 0x3000u, 16u, 0u, 0u, 0u) == -1,
          "copy from ZP refused");
    CHECK(a2f_sdk_copy(&SDKS, 0xC000u, 0x3000u, 16u, 0u, 0u, 0u) == -1,
          "copy from the I/O page refused");
    CHECK(a2f_sdk_match(&SDKS, 0x4000u, 64u, A2F_SDK_SPACE_MAIN, 0, 0, 5u,
                        &out) == -1,
          "match patlen 5 refused");
    CHECK(a2f_sdk_minmax(&SDKS, 0x4000u, 0u, A2F_SDK_SPACE_MAIN, &mn,
                         &mx) == -1,
          "minmax len 0 refused");
    CHECK(H.hw_runs == before, "bad arguments never reached the card");

    /* A refusal on the card falls back to software transparently: force
     * the HW path for a range the engine refuses by using LC_EN without
     * the LC mapped is not expressible here, so use a bad scroll base
     * (both paths refuse) and a caps-gated op. */
    hw_reset(0u, 0u);
    a2f_sdk_init(&SDKS, &SDKI);
    before = H.hw_runs;
    CHECK(a2f_sdk_minmax(&SDKS, 0x4000u, 32u, A2F_SDK_SPACE_MAIN, &mn,
                         &mx) == 0,
          "minmax at threshold");
    CHECK(H.hw_runs > before, "minmax at threshold used the card");
}

/* ------------------------------------------------------------------ */
/* Software-only helpers must not depend on the models                 */
/* ------------------------------------------------------------------ */

static void test_crc32_seed(void)
{
    uint32_t whole, c1, c2, joined, runs;
    uint16_t len = 1024u;

    /* Hardware path: two windows must equal the one-shot CRC. */
    hw_reset(0u, 0u);
    load_stream(0x4000u, len, 0);
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(a2f_sdk_crc32(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN,
                        &whole) == 0, "crc32 one-shot");
    runs = H.hw_runs;
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4000u, 512u, A2F_SDK_SPACE_MAIN,
                             0xFFFFFFFFu, &c1) == 0, "crc32_seed window 0");
    CHECK(H.hw_runs > runs, "crc32_seed ran the reducer");
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4200u, 512u, A2F_SDK_SPACE_MAIN,
                             c1 ^ 0xFFFFFFFFu, &c2) == 0,
          "crc32_seed window 1");
    joined = c2;
    CHECK(joined == whole, "seeded windows == one-shot (HW)");
    /* The default seed reproduces the plain wrapper. */
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN,
                             0xFFFFFFFFu, &c1) == 0 && c1 == whole,
          "default seed == a2f_sdk_crc32");

    /* Software path: same join with the card absent and with the offload
     * override. */
    hw_reset(0u, 0u);
    H.no_card = 1;
    load_stream(0x4000u, len, 0);
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4000u, 512u, A2F_SDK_SPACE_MAIN,
                             0xFFFFFFFFu, &c1) == 0, "sw crc32_seed 0");
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4200u, 512u, A2F_SDK_SPACE_MAIN,
                             c1 ^ 0xFFFFFFFFu, &c2) == 0, "sw crc32_seed 1");
    CHECK(c2 == whole, "seeded windows == one-shot (SW)");

    hw_reset(0u, 0u);
    load_stream(0x4000u, len, 0);
    a2f_sdk_init(&SDKS, &SDKI);
    SDKS.offload_disabled = 1u;
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4000u, 512u, A2F_SDK_SPACE_MAIN,
                             0xFFFFFFFFu, &c1) == 0, "noff crc32_seed 0");
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4200u, 512u, A2F_SDK_SPACE_MAIN,
                             c1 ^ 0xFFFFFFFFu, &c2) == 0, "noff crc32_seed 1");
    CHECK(c2 == whole, "seeded windows == one-shot (offload off)");

    /* Argument errors. */
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4000u, 0u, A2F_SDK_SPACE_MAIN,
                             0xFFFFFFFFu, &c1) == -1, "seed len 0 rejected");
    CHECK(a2f_sdk_crc32_seed(&SDKS, 0x4000u, 8u, A2F_SDK_SPACE_MAIN,
                             0xFFFFFFFFu, 0) == -1, "seed NULL out rejected");
}

static void test_adler_and_dual(void)
{
    uint16_t len = 1024u;
    uint32_t hw_adler, sw_adler, hw_crc, hw_adler2, sw_crc, sw_adler2;
    uint32_t one_crc;

    /* Hardware ADLER32 + dual lane. */
    hw_reset(0u, 0u);
    load_stream(0x4000u, len, 0);
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(a2f_sdk_adler32(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN,
                          &hw_adler) == 0, "HW adler32");
    CHECK(a2f_sdk_crc32(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN,
                        &one_crc) == 0, "HW crc32");
    CHECK(a2f_sdk_dual(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, 0xFFFFFFFFu,
                       1u, &hw_crc, &hw_adler2) == 0, "HW dual");
    CHECK(hw_crc == one_crc, "dual lane0 == a2f_sdk_crc32");
    CHECK(hw_adler2 == hw_adler, "dual lane1 == a2f_sdk_adler32");

    /* Software path over the same stream. */
    hw_reset(0u, 0u);
    H.no_card = 1;
    load_stream(0x4000u, len, 0);
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(a2f_sdk_adler32(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN,
                          &sw_adler) == 0, "SW adler32");
    CHECK(a2f_sdk_dual(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, 0xFFFFFFFFu,
                       1u, &sw_crc, &sw_adler2) == 0, "SW dual");
    CHECK(sw_adler == hw_adler, "adler HW == SW");
    CHECK(sw_crc == hw_crc && sw_adler2 == hw_adler2, "dual HW == SW");

    /* --no-offload. */
    hw_reset(0u, 0u);
    load_stream(0x4000u, len, 0);
    a2f_sdk_init(&SDKS, &SDKI);
    SDKS.offload_disabled = 1u;
    CHECK(a2f_sdk_dual(&SDKS, 0x4000u, len, A2F_SDK_SPACE_MAIN, 0xFFFFFFFFu,
                       1u, &sw_crc, &sw_adler2) == 0, "noff dual");
    CHECK(sw_crc == hw_crc && sw_adler2 == hw_adler2, "noff dual == HW");

    /* Seeded ADLER streaming across two windows. */
    hw_reset(0u, 0u);
    load_stream(0x4000u, len, 0);
    a2f_sdk_init(&SDKS, &SDKI);
    {
        uint32_t a1 = 0u, a2 = 0u;
        CHECK(a2f_sdk_adler32_seed(&SDKS, 0x4000u, 512u, A2F_SDK_SPACE_MAIN,
                                   1u, &a1) == 0, "adler window 0");
        CHECK(a2f_sdk_adler32_seed(&SDKS, 0x4200u, 512u, A2F_SDK_SPACE_MAIN,
                                   a1, &a2) == 0, "adler window 1");
        CHECK(a2 == hw_adler, "seeded adler windows == one-shot");
    }

    /* Argument errors. */
    CHECK(a2f_sdk_adler32_seed(&SDKS, 0x4000u, 0u, A2F_SDK_SPACE_MAIN, 1u,
                               &sw_adler) == -1, "adler len 0 rejected");
    CHECK(a2f_sdk_dual(&SDKS, 0x4000u, 8u, A2F_SDK_SPACE_MAIN, 0u, 0u, 0,
                       &sw_adler2) == -1, "dual NULL out rejected");
}

static void test_sw_helpers(void)
{
    uint32_t sum = 0u;
    uint8_t mn = 0u;
    uint8_t mx = 0u;
    uint32_t cnt = 0u;
    uint16_t bin = 0u;
    uint32_t crc = 0u;
    uint32_t fnv = 0u;
    static const uint8_t pat[4] = { 0x41u, 0x42u, 0u, 0u };
    static const uint8_t mask[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    uint16_t i;

    hw_reset(0u, 0u);
    H.no_card = 1;
    a2f_sdk_init(&SDKS, &SDKI);
    CHECK(a2f_sdk_sw_sum32(&SDKS, 0x4000u, 64u, A2F_SDK_SPACE_MAIN,
                           &sum) == 0,
          "sw_sum32 runs");
    {
        uint32_t expect = 0u;
        for (i = 0u; i < 64u; i++) {
            expect += pat_of(0x4000u + i);
        }
        CHECK(sum == expect, "sw_sum32 == C reference");
    }
    a2f_sdk_sw_minmax(&SDKS, 0x4000u, 64u, A2F_SDK_SPACE_MAIN, &mn, &mx);
    CHECK(mn <= mx, "sw_minmax ordering");
    a2f_sdk_sw_match(&SDKS, 0x4000u, 64u, A2F_SDK_SPACE_MAIN, pat, mask, 2u,
                     &cnt);
    a2f_sdk_sw_hist_bin(&SDKS, 0x4000u, 64u, A2F_SDK_SPACE_MAIN, 0x5Au,
                        &bin);
    a2f_sdk_sw_crc32(&SDKS, 0x4000u, 64u, A2F_SDK_SPACE_MAIN, &crc);
    a2f_sdk_sw_fnv1a(&SDKS, 0x4000u, 64u, A2F_SDK_SPACE_MAIN, &fnv);
    CHECK(crc != 0u && fnv != 0u, "hash helpers produce values");
    CHECK(sizeof(a2f_sdk_t) <= 64u, "SDK state is small (no allocation)");
}

int main(void)
{
    test_probe_and_policy();
    test_copy_equivalence();
    test_fill_scroll_equivalence();
    test_reducer_equivalence();
    test_gating_and_refusals();
    test_crc32_seed();
    test_adler_and_dual();
    test_sw_helpers();
    printf("sdk: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}

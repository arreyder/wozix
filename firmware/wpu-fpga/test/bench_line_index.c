/*
 * bench_line_index.c -- gh#52 HOST cycle benchmark for the bounded
 * speculative newline-offset index.
 *
 * Every cycle number is measured on the vendored //e-lite vrEmu6502
 * core from a hand-assembled 65C02 image that executes the same port
 * access shape as the SDK:
 *   - line index read: page select + 2 guards (STATUS + 12-byte burst)
 *     + CAPS + LINE_CAPS + 20-byte LINE_FLAGS..LINE_HI1 burst = 56 accesses.
 *   - newline count read: page select + 2 guards + 4-byte NL burst =
 *     36 accesses (the existing count reducer baseline).
 *   - software offset rescan: one pass over the same buffer that counts
 *     LF and stores up to 16 offsets.
 * The C model is armed and published before each measurement; payload
 * bytes, expected offsets and results are cross-checked by an oracle.
 * Output is deterministic and fails if the 512 B target lookup costs
 * more than a software rescan (the gh#52 stop condition).  Fallback
 * rows still pay for a software rescan, so their net_cyc is -line_cyc
 * (the lookup overhead only), never sw_cyc - line_cyc.
 */
#include "bench_reducer_cases.h"
#include "a2fpga_proactive.h"
#include "a2fpga_proactive_fs.h"
#include "a2fpga_proactive_sdk.h"

#define BUF_BASE   0x4000u
#define Q_STATUS   0xE610u
#define Q_STATUS2  0xE611u
#define Q_FEAT_CAPS 0xE612u
#define Q_CAPS     0xE613u
#define Q_BUF      0xE614u /* 20 bytes: flags,count,lo0..15,hi0,hi1 */
#define Q_GUARD    0xE630u /* 12 bytes */
#define Q_NL       0xE640u /* 4 bytes */
#define SW_OUT_LO  0xE650u /* 16 bytes */
#define SW_OUT_HI  0xE660u /* 16 bytes */
#define SW_CNT     0xE670u /* 2 bytes */
#define SW_N       0xE672u
#define ZP_PTR     0x20u
#define ZP_END     0x22u
#define ZP_OFF     0x24u
#define ZP_CNT     0x26u
#define ZP_OUTN    0x28u

enum {
    SWL_LOOP = 0, SWL_NEXT, SWL_NO_HIC, SWL_SKIP_STORE, SWL_NO_OFF_HI,
    SWL_NO_PTR_HI, SWL_DONE
};

static a2f_proactive_t g_pro;

static int pwin_read(bh_dev_t *d, uint8_t off, uint8_t *out)
{
    return a2f_pro_port_read((a2f_proactive_t *)d->ctx, off, out);
}

static int pwin_write(bh_dev_t *d, uint8_t off, uint8_t val)
{
    if (off == A2F_PRO_EXT_BANK) {
        return 0; /* page selects are a tap-window concern in this model */
    }
    return a2f_pro_port_write((a2f_proactive_t *)d->ctx, off, val);
}

static int pbusy(bh_dev_t *d)
{
    return a2f_pro_busy((a2f_proactive_t *)d->ctx);
}

static void ptick(bh_dev_t *d)
{
    (void)a2f_pro_cycle((a2f_proactive_t *)d->ctx);
}

static void psnoop(bh_dev_t *d, uint16_t addr, uint8_t val)
{
    (void)a2f_pro_bus_write((a2f_proactive_t *)d->ctx, addr, val,
                            A2F_PRO_FLAG_WRITE);
}

static const bh_dev_t g_pro_dev = {
    .win_read = pwin_read,
    .win_write = pwin_write,
    .busy = pbusy,
    .tick = ptick,
    .ctx = &g_pro,
    .snoop = psnoop
};

static void card_reset(void)
{
    bh_default_dev = &g_pro_dev;
    mem_init();
    (void)a2f_pro_init(&g_pro, &B.bus);
}

static void card_publish(const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_BANK);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, A2F_PRO_BANK_MAIN);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_BASE_LO);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, (uint8_t)BUF_BASE);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_BASE_HI);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA,
                             (uint8_t)(BUF_BASE >> 8));
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_LEN_LO);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, (uint8_t)len);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_LEN_HI);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, (uint8_t)(len >> 8));
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_GEN);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, 0x52u);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_IDTAG);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, 0x53u);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_CTRL);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, A2F_PRO_CTRL_ARM);
    for (i = 0u; i < len; i++) {
        (void)a2f_pro_bus_write(&g_pro, (uint16_t)(BUF_BASE + i), buf[i],
                                A2F_PRO_FLAG_WRITE);
        while (a2f_pro_cycle(&g_pro) != 0) {
        }
    }
}

/* one SDK rreg-shaped access: IDX write, DATA read/store */
static void emit_rreg_to(asmt *a, uint8_t idx, uint16_t dst)
{
    a_imm(a, 0xA9, idx);
    a_abs(a, 0x8D, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_IDX);
    a_abs(a, 0xAD, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_DATA);
    a_abs(a, 0x8D, dst);
}

/* auto-increment burst: IDX|0x80 write, n DATA reads/stores */
static void emit_burst_to(asmt *a, uint8_t idx, uint16_t dst, uint8_t n)
{
    uint8_t k;
    a_imm(a, 0xA9, (uint8_t)(idx | 0x80u));
    a_abs(a, 0x8D, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_IDX);
    for (k = 0u; k < n; k++) {
        a_abs(a, 0xAD, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_DATA);
        a_abs(a, 0x8D, (uint16_t)(dst + k));
    }
}

static void emit_page_select(asmt *a)
{
    a_imm(a, 0xA9, A2F_PRO_EXT_BANK_PRO);
    a_abs(a, 0x8D, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_BANK);
}

static void emit_guard(asmt *a, uint16_t stat_dst)
{
    emit_rreg_to(a, A2F_PRO_REG_STATUS, stat_dst);
    emit_burst_to(a, A2F_PRO_REG_GEN_LAT, Q_GUARD, 12u);
}

static int emit_line_driver(asmt *a)
{
    a_init(a);
    emit_page_select(a);
    emit_guard(a, Q_STATUS);
    emit_rreg_to(a, A2F_PRO_REG_CAPS, Q_FEAT_CAPS);
    emit_rreg_to(a, A2F_PRO_REG_LINE_CAPS, Q_CAPS);
    emit_burst_to(a, A2F_PRO_REG_LINE_FLAGS, Q_BUF, 20u);
    emit_guard(a, Q_STATUS2);
    a_raw(a, 0x60);
    return a_finish(a);
}

static int emit_count_driver(asmt *a)
{
    a_init(a);
    emit_page_select(a);
    emit_guard(a, Q_STATUS);
    emit_burst_to(a, A2F_PRO_REG_NL0, Q_NL, 4u);
    emit_guard(a, Q_STATUS2);
    a_raw(a, 0x60);
    return a_finish(a);
}

/* software offset scan: count LF + store up to 16 offsets, exact count */
static int emit_sw_scan(asmt *a, uint16_t base, uint16_t len)
{
    uint16_t end = (uint16_t)(BUF_BASE + len);
    a_init(a);
    a_imm(a, 0xA9, (uint8_t)BUF_BASE);
    a_imm(a, 0x85, ZP_PTR);
    a_imm(a, 0xA9, (uint8_t)(BUF_BASE >> 8));
    a_imm(a, 0x85, ZP_PTR + 1u);
    a_imm(a, 0xA9, (uint8_t)end);
    a_imm(a, 0x85, ZP_END);
    a_imm(a, 0xA9, (uint8_t)(end >> 8));
    a_imm(a, 0x85, ZP_END + 1u);
    a_imm(a, 0xA9, 0u);
    a_imm(a, 0x85, ZP_OFF);
    a_imm(a, 0x85, ZP_OFF + 1u);
    a_imm(a, 0x85, ZP_CNT);
    a_imm(a, 0x85, ZP_CNT + 1u);
    a_imm(a, 0x85, ZP_OUTN);
    a_lbl(a, SWL_LOOP, base);
    a_imm(a, 0xA0, 0u); /* LDY #0 */
    a_imm(a, 0xB1, ZP_PTR); /* LDA (ptr),Y */
    a_imm(a, 0xC9, 0x0Au); /* CMP #'\n' */
    a_branch(a, 0xD0, SWL_NEXT, base);
    a_imm(a, 0xE6, ZP_CNT); /* INC count_lo */
    a_branch(a, 0xD0, SWL_NO_HIC, base);
    a_imm(a, 0xE6, ZP_CNT + 1u);
    a_lbl(a, SWL_NO_HIC, base);
    a_imm(a, 0xA5, ZP_OUTN); /* LDA outn */
    a_imm(a, 0xC9, 16u);
    a_branch(a, 0xB0, SWL_SKIP_STORE, base);
    a_imm(a, 0xA4, ZP_OUTN); /* LDY outn */
    a_imm(a, 0xA5, ZP_OFF);
    a_abs(a, 0x99, SW_OUT_LO); /* STA SW_OUT_LO,Y */
    a_imm(a, 0xA5, ZP_OFF + 1u);
    a_abs(a, 0x99, SW_OUT_HI);
    a_imm(a, 0xE6, ZP_OUTN);
    a_lbl(a, SWL_SKIP_STORE, base);
    a_lbl(a, SWL_NEXT, base);
    a_imm(a, 0xE6, ZP_OFF);
    a_branch(a, 0xD0, SWL_NO_OFF_HI, base);
    a_imm(a, 0xE6, ZP_OFF + 1u);
    a_lbl(a, SWL_NO_OFF_HI, base);
    a_imm(a, 0xE6, ZP_PTR);
    a_branch(a, 0xD0, SWL_NO_PTR_HI, base);
    a_imm(a, 0xE6, ZP_PTR + 1u);
    a_lbl(a, SWL_NO_PTR_HI, base);
    a_imm(a, 0xA5, ZP_PTR + 1u);
    a_imm(a, 0xC5, ZP_END + 1u);
    a_branch(a, 0xD0, SWL_LOOP, base);
    a_imm(a, 0xA5, ZP_PTR);
    a_imm(a, 0xC5, ZP_END);
    a_branch(a, 0xD0, SWL_LOOP, base);
    a_lbl(a, SWL_DONE, base);
    a_imm(a, 0xA5, ZP_CNT);
    a_abs(a, 0x8D, SW_CNT);
    a_imm(a, 0xA5, ZP_CNT + 1u);
    a_abs(a, 0x8D, SW_CNT + 1u);
    a_imm(a, 0xA5, ZP_OUTN);
    a_abs(a, 0x8D, SW_N);
    a_raw(a, 0x60);
    return a_finish(a);
}

static uint64_t run_guest_image(const asmt *as, uint16_t base)
{
    uint64_t cycles;
    memcpy(&B.lc_hi[base - LC_BASE], as->buf, as->len);
    cpu_init(base);
    cycles = run_to_halt(0);
    cpu_free();
    return cycles;
}

/* deterministic payload builder */
static void build_payload(uint16_t len, int kind, uint8_t *buf)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        buf[i] = (uint8_t)(0x20u + (i & 0x3Fu));
    }
    if (kind == 0) { /* typical 512: 9 lines */
        static const uint16_t offs[9] = {
            0u, 1u, 63u, 64u, 255u, 256u, 257u, 300u, 511u
        };
        unsigned k;
        for (k = 0u; k < 9u; k++) {
            if (offs[k] < len) {
                buf[offs[k]] = 0x0Au;
            }
        }
    } else if (kind == 1) { /* text 256: 8 lines */
        for (i = 31u; i < len; i = (uint16_t)(i + 32u)) {
            buf[i] = 0x0Au;
        }
    } else if (kind == 2) { /* short 64: 4 lines */
        buf[3] = 0x0Au; buf[15] = 0x0Au;
        buf[31] = 0x0Au; buf[47] = 0x0Au;
    } else if (kind == 3) { /* tiny 16: 1 line */
        buf[7] = 0x0Au;
    } else if (kind == 4) { /* empty 512 */
        /* no LF */
    } else if (kind == 5) { /* binary 512 */
        if (len > 0u) buf[0] = 0x00u;
        if (len > 100u) buf[100] = 0x0Du;
        if (len > 255u) buf[255] = 0x0Au;
        if (len > 400u) buf[400] = 0xFFu;
        if (len > 511u) buf[511] = 0x0Au;
    } else if (kind == 6) { /* dense 512: 64 LFs -> overflow */
        for (i = 0u; i < len; i = (uint16_t)(i + 8u)) {
            buf[i] = 0x0Au;
        }
    } else if (kind == 7) { /* wide 513: 3 LFs -> unsupported */
        if (len > 0u) buf[0] = 0x0Au;
        if (len > 256u) buf[256] = 0x0Au;
        if (len > 512u) buf[512] = 0x0Au;
    }
}

typedef struct {
    const char *name;
    uint16_t len;
    int kind;
    int target;
} case_t;

static void print_row(const char *name, uint16_t len, uint16_t nl,
                      const char *result, uint8_t hit, uint16_t offs,
                      unsigned unused, unsigned off_bytes,
                      uint64_t line_cyc, uint64_t count_cyc,
                      uint64_t sw_cyc, long long net)
{
    printf("%-12s %4u %4u %-10s %3u %5u %5u %6u %9llu %9llu %9llu %+9lld %9llu\n",
           name, (unsigned)len, (unsigned)nl, result, (unsigned)hit,
           (unsigned)offs, unused, off_bytes,
           (unsigned long long)line_cyc,
           (unsigned long long)count_cyc,
           (unsigned long long)sw_cyc, net,
           (unsigned long long)(line_cyc - count_cyc));
}

int main(void)
{
    static const case_t cases[] = {
        { "typical-512", 512u, 0, 1 },
        { "text-256",    256u, 1, 0 },
        { "short-64",     64u, 2, 0 },
        { "tiny-16",      16u, 3, 0 },
        { "empty-512",   512u, 4, 1 },
        { "binary-512",  512u, 5, 1 },
        { "dense-512",   512u, 6, 1 },
        { "wide-513",    513u, 7, 0 }
    };
    uint8_t buf[513];
    uint16_t oracle[513];
    uint8_t fs_buf[513];
    size_t ci;
    unsigned valid_hits = 0;
    unsigned fallback = 0;
    unsigned total_unused = 0;
    unsigned total_off_bytes = 0;
    uint64_t total_line = 0u, total_sw = 0u, total_count = 0u;
    long long total_net = 0;
    int failures = 0;

    if (bh_lc_cell_conflict(Q_STATUS, (uint16_t)(Q_BUF + 20u)) != 0 ||
        bh_lc_cell_conflict(Q_GUARD, (uint16_t)(Q_NL + 4u)) != 0 ||
        bh_lc_cell_conflict(SW_OUT_LO, (uint16_t)(SW_N + 1u)) != 0) {
        printf("bench_line_index: LC cell conflict\n");
        return 1;
    }
    printf("line-index bench (65C02 vrEmu6502; port shape = SDK 56/36 accesses)\n");
    printf("%-12s %4s %4s %-10s %3s %5s %5s %6s %9s %9s %9s %9s %9s\n",
           "case", "len", "nl", "result", "hit", "offs", "unused",
           "offB", "line_cyc", "cnt_cyc", "sw_cyc", "net_cyc", "premium");

    for (ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
        const case_t *c = &cases[ci];
        asmt line_as, count_as, sw_as;
        uint16_t n = 0u;
        uint16_t i;
        uint64_t line_cyc, count_cyc, sw_cyc;
        uint8_t flags, count, caps, feat_caps;
        long long row_net;
        uint16_t hw_offs[16];
        uint16_t hi;
        uint16_t sw_cnt;
        unsigned sw_n;
        int ok = 1;
        const char *result = "?";
        uint8_t hit = 0u;
        uint16_t offs_ret = 0u;
        unsigned unused = 0u;
        unsigned off_bytes = 0u;

        build_payload(c->len, c->kind, buf);
        for (i = 0u; i < c->len; i++) {
            if (buf[i] == 0x0Au) {
                oracle[n++] = i;
            }
        }
        memcpy(fs_buf, buf, c->len);

        /* 1. hardware line-index query driver */
        card_reset();
        memcpy(&B.main_ram[BUF_BASE], buf, c->len);
        card_publish(buf, c->len);
        if (emit_line_driver(&line_as) != 0) {
            printf("bench_line_index: emit line driver failed\n");
            return 1;
        }
        line_cyc = run_guest_image(&line_as,
                                   (uint16_t)(LC_BASE + OFF_COPY));
        flags = B.lc_hi[Q_BUF - LC_BASE];
        count = B.lc_hi[Q_BUF + 1u - LC_BASE];
        feat_caps = B.lc_hi[Q_FEAT_CAPS - LC_BASE];
        caps = B.lc_hi[Q_CAPS - LC_BASE];
        hi = (uint16_t)B.lc_hi[Q_BUF + 18u - LC_BASE] |
             (uint16_t)((uint16_t)B.lc_hi[Q_BUF + 19u - LC_BASE] << 8);
        if ((feat_caps & A2F_PRO_CAP_LINE_INDEX) == 0u ||
            caps != A2F_PRO_LINE_CAPS) {
            ok = 0;
        }
        for (i = 0u; i < 16u; i++) {
            hw_offs[i] = (uint16_t)B.lc_hi[Q_BUF + 2u + i - LC_BASE] |
                         (uint16_t)(((hi >> i) & 1u) << 8);
        }

        /* 2. hardware existing count-reducer driver (36 accesses) */
        card_reset();
        memcpy(&B.main_ram[BUF_BASE], buf, c->len);
        card_publish(buf, c->len);
        if (emit_count_driver(&count_as) != 0) {
            printf("bench_line_index: emit count driver failed\n");
            return 1;
        }
        count_cyc = run_guest_image(&count_as,
                                    (uint16_t)(LC_BASE + OFF_COPY));
        {
            uint32_t hwnl = (uint32_t)B.lc_hi[Q_NL - LC_BASE] |
                            ((uint32_t)B.lc_hi[Q_NL + 1u - LC_BASE] << 8) |
                            ((uint32_t)B.lc_hi[Q_NL + 2u - LC_BASE] << 16) |
                            ((uint32_t)B.lc_hi[Q_NL + 3u - LC_BASE] << 24);
            if (hwnl != (uint32_t)n) {
                ok = 0;
            }
        }

        /* 3. software rescan on the same payload */
        mem_init();
        memcpy(&B.main_ram[BUF_BASE], buf, c->len);
        if (emit_sw_scan(&sw_as, (uint16_t)(LC_BASE + OFF_COPY), c->len) != 0) {
            printf("bench_line_index: emit sw scan failed\n");
            return 1;
        }
        sw_cyc = run_guest_image(&sw_as, (uint16_t)(LC_BASE + OFF_COPY));
        sw_cnt = (uint16_t)B.lc_hi[SW_CNT - LC_BASE] |
                 (uint16_t)((uint16_t)B.lc_hi[SW_CNT + 1u - LC_BASE] << 8);
        sw_n = B.lc_hi[SW_N - LC_BASE];
        if (sw_cnt != n ||
            (unsigned)sw_n != (unsigned)(n < 16u ? n : 16u)) {
            ok = 0;
        }
        for (i = 0u; i < (uint16_t)(n < 16u ? n : 16u); i++) {
            uint16_t got = (uint16_t)B.lc_hi[SW_OUT_LO + i - LC_BASE] |
                           (uint16_t)((uint16_t)
                                      B.lc_hi[SW_OUT_HI + i - LC_BASE] << 8);
            if (got != oracle[i]) {
                ok = 0;
            }
        }

        /* result classification mirrors the FS/SDK contract */
        if (flags == A2F_PRO_LINE_F_COMPLETE) {
            result = "VALID";
            hit = 1u;
            offs_ret = count;
            if (count > 16u || count != n || count > A2F_PRO_LINE_CAP) {
                ok = 0;
            }
            for (i = 0u; i < count; i++) {
                if (hw_offs[i] != oracle[i]) {
                    ok = 0;
                }
            }
            unused = (unsigned)(A2F_PRO_LINE_CAP - count);
            off_bytes = (unsigned)(count * 2u);
            valid_hits++;
        } else if (flags == A2F_PRO_LINE_F_OVERFLOW) {
            result = "OVERFLOW";
            fallback++;
            unused = A2F_PRO_LINE_CAP;
            if (count != 0u || n <= A2F_PRO_LINE_CAP) {
                ok = 0;
            }
        } else if (flags == A2F_PRO_LINE_F_UNSUPPORTED) {
            result = "UNSUPPORT";
            fallback++;
            unused = A2F_PRO_LINE_CAP;
            if (count != 0u || c->len <= A2F_PRO_LINE_CAP * 32u) {
                ok = 0;
            }
        } else {
            result = "BADFLAGS";
            ok = 0;
        }

        /* FS software fallback cross-check on the same payload */
        {
            uint16_t cnt = 0u;
            int frc = a2f_pro_fs_line_scan(fs_buf, c->len, oracle, 512u,
                                           &cnt);
            if (frc != A2F_PRO_FS_OK || cnt != n) {
                ok = 0;
            }
        }
        row_net = hit ? ((long long)sw_cyc - (long long)line_cyc)
                      : -(long long)line_cyc;
        print_row(c->name, c->len, n, result, hit, offs_ret, unused,
                  off_bytes, line_cyc, count_cyc, sw_cyc, row_net);
        if (!ok) {
            printf("bench_line_index: FAIL %s validation\n", c->name);
            failures++;
        }
        if (c->target && line_cyc >= sw_cyc) {
            printf("bench_line_index: STOP %s lookup %llu >= rescan %llu\n",
                   c->name, (unsigned long long)line_cyc,
                   (unsigned long long)sw_cyc);
            failures++;
        }
        total_line += line_cyc;
        total_count += count_cyc;
        total_sw += sw_cyc;
        total_net += row_net;
        total_unused += unused;
        total_off_bytes += off_bytes;
    }
    printf("summary: valid_hits=%u fallback=%u unused_slots=%u "
           "offset_bytes=%u line_cyc=%llu count_cyc=%llu sw_cyc=%llu "
           "net_cyc=%+lld\n",
           valid_hits, fallback, total_unused, total_off_bytes,
           (unsigned long long)total_line,
           (unsigned long long)total_count,
           (unsigned long long)total_sw,
           total_net);
    if (failures != 0) {
        printf("bench_line_index: FAIL (%d failures)\n", failures);
        return 1;
    }
    printf("bench_line_index: PASS\n");
    return 0;
}

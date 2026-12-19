/*
 * a2proactive -- A2FPGA proactive engine client (A2-1868/A2-1874,
 * GitHub #19).
 *
 * Publishes a 256-byte buffer through normal 65C02 stores into an armed
 * window and prints the streamed CRC32 + dirty bitmap.  With the card
 * present the result comes from the bus-observed engine (already
 * computed when the tool asks); without a card -- the normal case on a
 * stock //e -- a2fpga_proactive_snapshot() recomputes identically in
 * software, so the tool is always usable and reports which path ran.
 *
 * Modes:
 *   (default)      one snapshot
 *   --self-test    two deterministic patterns, each checked against the
 *                  local software CRC; prints SELFTEST PASS/FAIL
 *   --bench [N]    N publish+snapshot rounds (default 16) with 60 Hz
 *                  tick accounting; prints BENCH PASS/FAIL
 *
 * WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 force the software path (exact
 * values, a2f_sdk_init semantics) so the fail-closed route can be
 * exercised on a card-present machine too.
 *
 * Uses the maux userland transport (a2fpga_maux.h), which keeps the
 * process's own RAM mapping while still reading the real card window.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a2fpga_maux.h"
#include "a2fpga_proactive_sdk.h"
#include "a2fpga_proactive_trace.h"
#include "kstat.h"

static uint8_t buf[256];

static uint8_t pattern_a(unsigned i)
{
    return (uint8_t)(i * 7u + 3u);
}

static uint8_t pattern_b(unsigned i)
{
    return (uint8_t)(0xA5u ^ i);
}

static void publish(uint8_t (*pat)(unsigned), unsigned n)
{
    unsigned i;
    for (i = 0u; i < n; i++) {
        ((volatile uint8_t *)buf)[i] = pat(i);
    }
}

static int run_case(a2f_pro_sdk_t *s, uint8_t (*pat)(unsigned), unsigned n,
                    uint32_t *crc_out, uint8_t *via_hw_out,
                    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS])
{
    uint32_t crc = 0u;
    uint8_t via_hw = 0u;

    publish(pat, n);
    if (a2fpga_proactive_snapshot(s, buf, (uint16_t)n, &crc, dirty,
                                  &via_hw) != A2F_PRO_SDK_OK) {
        return -1;
    }
    if (crc_out != NULL) {
        *crc_out = crc;
    }
    if (via_hw_out != NULL) {
        *via_hw_out = via_hw;
    }
    return 0;
}

/* A2-1889: replay the A2-1885 held-out trace and print the streaming
 * counters so a later PHYSICAL run can compare against the RTL numbers
 * (req/adv/hits/range/drops); stall and max_occ are RTL-sim-only. */
static int counters_mode(a2f_pro_sdk_t *s, uint16_t base, uint16_t len)
{
    a2f_pro_trace_t t;
    a2f_pro_sdk_counters_t cnt;
    uint16_t addr;
    uint8_t data;
    unsigned req = 0u;
    int rc;

    (void)a2fpga_proactive_arm(s, base, len);
    a2f_pro_trace_begin(&t);
    while (a2f_pro_trace_next(&t, &addr, &data) != 0) {
        s->io->write(s->io->ctx, addr, data);
        req++;
    }
    rc = a2f_pro_sdk_counters(s, &cnt);
    if (rc == A2F_PRO_SDK_OK) {
        printf("a2proactive: counters req=%u adv=%lu hits=%lu range=%lu "
               "drops=%lu fifo=%u stall=n/a max_occ=n/a\n",
               req, (unsigned long)cnt.moved, (unsigned long)cnt.hits,
               (unsigned long)cnt.range, (unsigned long)cnt.drops,
               (unsigned)cnt.fifo);
    } else {
        printf("a2proactive: counters req=%u card absent -- adv/hits/"
               "range/drops/stall/max_occ n/a\n", req);
    }
    return 0;
}

static unsigned long now_ticks(int *have)
{
    struct maux_kstat_sys ks;
    struct maux_tickinfo ti;

    if (maux_kstat_sys(&ks) == 0) {
        if (have != NULL) {
            *have = 1;
        }
        return (unsigned long)ks.ticks;
    }
    if (maux_tick(&ti) == 0) {
        if (have != NULL) {
            *have = 1;
        }
        return (unsigned long)ti.ticks;
    }
    if (have != NULL) {
        *have = 0;
    }
    return 0ul;
}

static int self_test(a2f_pro_sdk_t *s, uint16_t base, uint16_t len)
{
    static const char *names[2] = { "a", "b" };
    uint32_t crc = 0u;
    uint32_t expect;
    uint8_t via_hw = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    int fails = 0;
    int k;

    for (k = 0; k < 2; k++) {
        uint8_t (*pat)(unsigned) = (k == 0) ? pattern_a : pattern_b;
        int armed = (a2fpga_proactive_arm(s, base, len) == A2F_PRO_SDK_OK);
        (void)armed; /* ABSENT/RANGE still exercises the fail-closed path */
        if (run_case(s, pat, len, &crc, &via_hw, dirty) != 0) {
            printf("a2proactive: self-test %d pattern=%s status=IO-ERROR\n",
                   k + 1, names[k]);
            return 1;
        }
        publish(pat, len);
        expect = a2f_pro_sdk_sw_crc32(buf, len);
        {
            int ok = (crc == expect);
            if (!ok) {
                fails++;
            }
            printf("a2proactive: self-test %d pattern=%s via_hw=%u "
                   "crc=%08lx expect=%08lx dirty0=%02x status=%s\n",
                   k + 1, names[k], (unsigned)via_hw, (unsigned long)crc,
                   (unsigned long)expect, (unsigned)dirty[0],
                   ok ? "PASS" : "FAIL");
        }
    }
    printf("SELFTEST %s\n", fails == 0 ? "PASS" : "FAIL");
    return fails == 0 ? 0 : 1;
}

static int bench(a2f_pro_sdk_t *s, uint16_t base, uint16_t len, unsigned rounds)
{
    uint32_t crc = 0u;
    uint32_t expect;
    uint8_t via_hw = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    unsigned long t0, t1;
    int have = 0;
    unsigned k;
    int fails = 0;

    t0 = now_ticks(&have);
    for (k = 0u; k < rounds; k++) {
        (void)a2fpga_proactive_arm(s, base, len);
        if (run_case(s, pattern_a, len, &crc, &via_hw, dirty) != 0) {
            printf("a2proactive: bench round=%u status=IO-ERROR\n", k + 1u);
            return 1;
        }
    }
    t1 = now_ticks(&have);
    publish(pattern_a, len);
    expect = a2f_pro_sdk_sw_crc32(buf, len);
    if (crc != expect) {
        fails++;
    }
    printf("a2proactive: bench rounds=%u via_hw=%u crc=%08lx expect=%08lx "
           "ticks=%lu status=%s\n",
           rounds, (unsigned)via_hw, (unsigned long)crc,
           (unsigned long)expect, have ? (t1 - t0) : 0ul,
           fails == 0 ? "PASS" : "FAIL");
    printf("BENCH %s\n", fails == 0 ? "PASS" : "FAIL");
    return fails == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint16_t base = (uint16_t)(uintptr_t)buf;
    uint16_t len = (uint16_t)sizeof(buf);

    a2f_maux_io_init(&io);
    if (a2f_pro_sdk_probe(&s, &io) != 0) {
        printf("a2proactive: transport init failed\n");
        return 1;
    }
    if (!s.present) {
        printf("a2proactive: card absent (EXT_IDX != %02x) -- software\n",
               A2F_PRO_SDK_ID);
    }

    if (argc > 1 && strcmp(argv[1], "--self-test") == 0) {
        return self_test(&s, base, len);
    }
    if (argc > 1 && strcmp(argv[1], "--bench") == 0) {
        unsigned rounds = (argc > 2) ? (unsigned)atoi(argv[2]) : 16u;
        if (rounds == 0u || rounds > 1000u) {
            rounds = 16u;
        }
        return bench(&s, base, len, rounds);
    }
    if (argc > 1 && strcmp(argv[1], "--counters") == 0) {
        return counters_mode(&s, base, len);
    }
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 ||
                     strcmp(argv[1], "-h") == 0)) {
        printf("usage: a2proactive [--self-test | --bench [N] | --counters | --help]\n");
        printf("  256-byte window snapshot via the A2FPGA proactive engine\n");
        printf("  env: WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 force software\n");
        return 0;
    }

    (void)a2fpga_proactive_arm(&s, base, len);
    if (run_case(&s, pattern_a, len, &crc, &via_hw, dirty) != 0) {
        printf("a2proactive: snapshot failed\n");
        return 1;
    }
    printf("a2proactive: %u bytes via_hw=%u crc=%08lx dirty0=%02x\n",
           (unsigned)len, (unsigned)via_hw, (unsigned long)crc,
           (unsigned)dirty[0]);
    return 0;
}

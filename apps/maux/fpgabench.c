/* fpgabench -- native A2FPGA bulk-I/O + streaming-reducer benchmark (A2-1674).
 *
 * Bridges the portable A2-1660 SDK (firmware/wpu-fpga/src/a2fpga_sdk.c)
 * into Wozix userland: the same source that runs against the host model
 * drives the slot-4 A2FPGA window on the guest, and every path falls back
 * to a clean 65C02 software implementation when the card is absent or the
 * offload override is set.
 *
 *   fpgabench --status                 probe presence/caps/lanes
 *   fpgabench --bulkio                 fill/copy/overlap/scroll self-check
 *   fpgabench --reduce                 reducer self-check + tick timing
 *   fpgabench --verify                 offload vs 65C02, bit for bit
 *   fpgabench [--no-offload] [--lanes 1|2|4]
 *
 * 0 kernel bytes: everything here is userland and the SDK reaches the card
 * through direct slot-4 I/O reads/writes (no driver, no syscall).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kstat.h>              /* struct maux_tickinfo, maux_tick */

#include "fpgabench_core.h"

/* The RAM window the SDK's software path and the model engines share.
 * Static, so the tool never allocates and stays inside $0200-$BFFF. */
static uint8_t fb_win[FB_BULKIO_SPAN];

/* Reducer self-check length (the host test sweeps 0/1/15/256/4096). */
#define FB_GUEST_LEN 0x200u

/* ------------------------------------------------------------------ */
/* Guest transport                                                     */
/* ------------------------------------------------------------------ */

/* Direct 65C02 bus access: RAM, the softswitches the SDK's software path
 * drives, and the A2FPGA slot-4 register window all answer here. */
static uint8_t g_read(void *ctx, uint16_t addr)
{
    (void)ctx;
    return *(volatile uint8_t *)addr;
}

/* A maux user process runs in AUX RAM: RAMRD/RAMWRT are 1 at entry (probed
 * below), so its code and data live in the selected aux bank.  The SDK's
 * software path toggles those softswitches for its own data accesses, but a
 * toggle to MAIN would also redirect the CPU's instruction fetch (the
 * process's code is in aux) and the tool would execute garbage -- the
 * A2FPGA bulkio spec's "execute from $D000-$FFFF while the switches are
 * engine-owned" rule, restated for the software fallback.
 *
 * The transport therefore keeps the process's own mapping: the SDK's
 * MAIN-space accesses read/write the process's aux memory (which is what
 * "the caller's RAM" means here) and the RAMRD/RAMWRT writes are dropped.
 * The status reads still report the real switch state, so the SDK saves and
 * restores 1 correctly. */
static void g_write(void *ctx, uint16_t addr, uint8_t v)
{
    (void)ctx;
    if (addr == A2F_BULKIO_SW_RAMRD_OFF || addr == A2F_BULKIO_SW_RAMRD_ON ||
        addr == A2F_BULKIO_SW_RAMWRT_OFF || addr == A2F_BULKIO_SW_RAMWRT_ON) {
        return;
    }
    *(volatile uint8_t *)addr = v;
}

static const char *g_getenv(void *ctx, const char *name)
{
    (void)ctx;
    return getenv(name);
}

static uint32_t g_ticks(void *ctx)
{
    struct maux_tickinfo t;
    (void)ctx;
    if (maux_tick(&t) != 0) {
        return 0u;
    }
    return (uint32_t)t.ticks;
}

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */

static void usage(void)
{
    printf("usage: fpgabench [--status|--bulkio|--reduce|--verify]\n");
    printf("                 [--no-offload] [--lanes 1|2|4]\n");
    printf("  --status      probe A2FPGA bulkio/reducer presence, caps, lanes\n");
    printf("  --bulkio      fill/copy/overlap/scroll self-check + ticks\n");
    printf("  --reduce      sum32/minmax/match/hist/CRC32/FNV1a self-check\n");
    printf("  --verify      differential: offload vs 65C02 software\n");
    printf("  --no-offload  force the 65C02 software path\n");
    printf("  --lanes N     reducer lanes (default: card default)\n");
    printf("env: WOZIX_NO_OFFLOAD=1 or WOZIX_OFFLOAD=0 forces software\n");
}

static void print_status(const fb_status_t *st)
{
    printf("status: bulkio=%s caps=0x%02x reducer=%s rcaps=0x%02x "
           "lanes=%u offload=%s\n",
           st->bulkio_present ? "present" : "absent", (unsigned)st->bulkio_caps,
           st->reducer_present ? "present" : "absent", (unsigned)st->reducer_caps,
           (unsigned)st->lanes,
           st->offload_disabled ? "disabled" : "enabled");
}

static int print_result(const char *name, const fb_result_t *r)
{
    printf("%s: result=%s ops=%lu checks=%lu mismatches=%lu errors=%lu "
           "ticks=%lu\n",
           name, r->failed ? "FAIL" : "PASS",
           (unsigned long)r->ops, (unsigned long)r->checks,
           (unsigned long)r->mismatches, (unsigned long)r->errors,
           (unsigned long)r->ticks);
    return r->failed ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    fb_args_t args;
    a2f_sdk_t sdk;
    a2f_sdk_io_t io;
    fb_clock_t clk;
    uint16_t base;
    int rc = 0;

    if (fb_parse_args(argc, argv, &args) != 0) {
        printf("fpgabench: %s\n", args.err ? args.err : "bad arguments");
        usage();
        return 2;
    }
    if (args.cmd == FB_CMD_HELP) {
        usage();
        return 0;
    }
    if (args.cmd == FB_CMD_NONE) {
        args.cmd = FB_CMD_VERIFY;
    }

    io.ctx = 0;
    io.read = g_read;
    io.write = g_write;
    io.getenv = g_getenv;
    if (a2f_sdk_init(&sdk, &io) != 0) {
        printf("fpgabench: SDK init failed\n");
        return 2;
    }
    if (args.lanes != 0u) {
        if (a2f_sdk_set_lanes(&sdk, fb_lanes_code(args.lanes)) != 0) {
            printf("fpgabench: bad --lanes\n");
            return 2;
        }
    }
    if (args.no_offload) {
        sdk.offload_disabled = 1u;
    }

    base = (uint16_t)(uintptr_t)fb_win;
    clk.ctx = 0;
    clk.ticks = g_ticks;

    if (args.cmd == FB_CMD_STATUS) {
        fb_status_t st;
        fb_status_of(&sdk, &st);
        print_status(&st);
    } else if (args.cmd == FB_CMD_BULKIO) {
        fb_result_t r;
        fb_reset(&r);
        fb_check_bulkio(&sdk, base, &r, &clk);
        rc |= print_result("bulkio", &r);
    } else if (args.cmd == FB_CMD_REDUCE) {
        fb_result_t r;
        fb_reset(&r);
        fb_check_reduce(&sdk, base, FB_GUEST_LEN, &r, &clk);
        rc |= print_result("reduce", &r);
    } else if (args.cmd == FB_CMD_VERIFY) {
        fb_result_t r;
        fb_reset(&r);
        fb_check_reduce(&sdk, base, FB_GUEST_LEN, &r, &clk);
        fb_check_bulkio(&sdk, base, &r, &clk);
        fb_check_verify(&sdk, base, FB_GUEST_LEN, &r, &clk);
        fb_check_errors(&sdk, base, &r);
        rc |= print_result("verify", &r);
    }

    return rc;
}

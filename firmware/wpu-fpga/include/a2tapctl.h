/*
 * a2tapctl.h — 65C02 guest diagnostic CLI core (A2-1872, GitHub #18
 * Phase 3).
 *
 * The CLI talks to the A2FPGA passive-tap MMIO window through the
 * a2fpga_tap_guest helper and writes its output through a callback, so
 * the same core runs on the host (tests against the C register model)
 * and on a 65C02 target (console callback). No stdio, no dynamic
 * allocation, no 64-bit arithmetic.
 *
 * Subcommands:
 *   status            print armed/count/overflow/captured/filtered/...
 *   arm [all|io|slot] program the filter (default all), then ARM
 *   reset             ring reset + disarm
 *   clear-ovf         clear the overflow sticky bit
 *   drain [max]       drain up to max records (default: all) as text
 * Options:
 *   -s <0..7>         slot window (default 4)
 *   -h, --help        usage
 *
 * Exit codes: 0 ok, 2 usage/argument, 3 bounds, 4 no card / state.
 */
#ifndef A2TAPCTL_H
#define A2TAPCTL_H

#include "a2fpga_tap_guest.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*a2tapctl_out_fn)(void *ctx, const char *text);

/* Run the CLI. `bus` is the peek/poke seam; `out` receives whole lines
 * (NUL-terminated, no newline). Returns the exit code. */
int a2tapctl_main(int argc, char **argv, const a2f_guest_bus_t *bus,
                  a2tapctl_out_fn out, void *out_ctx);

#ifdef __cplusplus
}
#endif

#endif /* A2TAPCTL_H */

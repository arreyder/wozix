/*
 * a2tapctl.c — 65C02 guest diagnostic CLI for the A2FPGA passive tap
 * (A2-1872, GitHub #18 Phase 3). See include/a2tapctl.h.
 *
 * Fail-closed: slot range, argument ranges and the card ID are checked
 * before any bus access; unknown subcommands/options return usage.
 */
#include "a2tapctl.h"

#include <string.h>

#define A2TAPCTL_LINE 160u

static void out_line(a2tapctl_out_fn out, void *ctx, const char *text)
{
    if (out != NULL) {
        out(ctx, text);
    }
}

/* Minimal unsigned formatting (no stdio; 65C02-friendly). */
static unsigned fmt_u32(char *buf, uint32_t v)
{
    char tmp[10];
    unsigned n = 0u;
    unsigned i;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < sizeof(tmp));
    for (i = 0u; i < n; i++) {
        buf[i] = tmp[n - 1u - i];
    }
    return n;
}

static unsigned fmt_hex(char *buf, uint32_t v, unsigned digits)
{
    static const char hexd[] = "0123456789abcdef";
    unsigned i;
    for (i = 0u; i < digits; i++) {
        buf[i] = hexd[(v >> (4u * (digits - 1u - i))) & 0xFu];
    }
    return digits;
}

static void append(char *dst, unsigned *pos, const char *src)
{
    while (*src != '\0' && *pos < A2TAPCTL_LINE - 1u) {
        dst[(*pos)++] = *src++;
    }
    dst[*pos] = '\0';
}

static void append_u32(char *dst, unsigned *pos, uint32_t v)
{
    char tmp[12];
    unsigned n = fmt_u32(tmp, v);
    unsigned i;
    for (i = 0u; i < n && *pos < A2TAPCTL_LINE - 1u; i++) {
        dst[(*pos)++] = tmp[i];
    }
    dst[*pos] = '\0';
}

static void append_hex(char *dst, unsigned *pos, uint32_t v, unsigned digits)
{
    char tmp[10];
    unsigned n = fmt_hex(tmp, v, digits);
    unsigned i;
    for (i = 0u; i < n && *pos < A2TAPCTL_LINE - 1u; i++) {
        dst[(*pos)++] = tmp[i];
    }
    dst[*pos] = '\0';
}

static const char *usage_text =
    "usage: a2tapctl [-s 0..7] <status|arm [all|io|slot]|reset|clear-ovf|drain [max]>";

static int parse_u32(const char *s, uint32_t *out)
{
    uint32_t v = 0u;
    if (s == NULL || *s == '\0') {
        return -1;
    }
    while (*s != '\0') {
        if (*s < '0' || *s > '9') {
            return -1;
        }
        v = v * 10u + (uint32_t)(*s - '0');
        if (v > 0xFFFFu) {
            return -1;
        }
        s++;
    }
    *out = v;
    return 0;
}

static void print_status(a2tapctl_out_fn out, void *ctx,
                         const a2f_guest_t *g, uint8_t slot)
{
    a2f_guest_status_t st;
    char line[A2TAPCTL_LINE];
    unsigned p = 0u;

    line[0] = '\0';
    if (a2f_guest_status((a2f_guest_t *)g, &st) != A2F_GUEST_OK) {
        out_line(out, ctx, "a2tapctl: error: status failed");
        return;
    }
    append(line, &p, "a2tapctl: slot=");
    append_u32(line, &p, slot);
    append(line, &p, " armed=");
    append_u32(line, &p, st.armed);
    append(line, &p, " count=");
    append_u32(line, &p, st.count);
    append(line, &p, " overflow=");
    append_u32(line, &p, st.overflow);
    append(line, &p, " sticky=");
    append_u32(line, &p, st.overflow_sticky);
    append(line, &p, " captured=");
    append_u32(line, &p, st.captured);
    append(line, &p, " filtered=");
    append_u32(line, &p, st.filtered);
    append(line, &p, " triggers=");
    append_u32(line, &p, st.triggers);
    append(line, &p, " cycle=");
    append_u32(line, &p, st.cycle);
    out_line(out, ctx, line);
}

static int cmd_arm(a2tapctl_out_fn out, void *ctx, a2f_guest_t *g,
                   uint8_t slot, const char *mode)
{
    a2f_guest_filter_t f;
    char line[A2TAPCTL_LINE];
    unsigned p = 0u;

    memset(&f, 0, sizeof(f));
    if (mode == NULL || strcmp(mode, "all") == 0) {
        /* no filter */
    } else if (strcmp(mode, "io") == 0) {
        f.req_mask = A2F_FLAG_IOSEL;
        f.req_value = A2F_FLAG_IOSEL;
    } else if (strcmp(mode, "slot") == 0) {
        f.slot_mode = (uint8_t)A2F_TAP_SLOT_IO;
        f.slot_any = 1u;
    } else {
        out_line(out, ctx, "a2tapctl: error: arm mode must be all|io|slot");
        return 2;
    }
    if (a2f_guest_set_filter(g, &f) != A2F_GUEST_OK) {
        out_line(out, ctx, "a2tapctl: error: filter rejected");
        return 2;
    }
    if (a2f_guest_arm(g) != A2F_GUEST_OK) {
        out_line(out, ctx, "a2tapctl: error: arm failed");
        return 4;
    }
    line[0] = '\0';
    append(line, &p, "a2tapctl: armed slot=");
    append_u32(line, &p, slot);
    append(line, &p, " filter=");
    append(line, &p, (mode != NULL) ? mode : "all");
    out_line(out, ctx, line);
    return 0;
}

/* Static drain buffer (128 records = 1 KiB; a diagnostic tool, not a
 * data path). Larger rings drain their oldest 128 records. */
#define A2TAPCTL_DRAIN_MAX 128u
static a2f_tap_record_t g_recs[A2TAPCTL_DRAIN_MAX];

static int cmd_drain(a2tapctl_out_fn out, void *ctx, a2f_guest_t *g,
                     const char *max_arg)
{
    a2f_guest_status_t st;
    uint32_t want = 0u;
    uint32_t i;
    long n;
    char line[A2TAPCTL_LINE];
    unsigned p;

    if (a2f_guest_status(g, &st) != A2F_GUEST_OK) {
        out_line(out, ctx, "a2tapctl: error: status failed");
        return 4;
    }
    want = st.count;
    if (max_arg != NULL) {
        if (parse_u32(max_arg, &want) != 0) {
            out_line(out, ctx, "a2tapctl: error: drain max must be 0..65535");
            return 2;
        }
        if (want > st.count) {
            want = st.count;
        }
    }
    if (want > A2TAPCTL_DRAIN_MAX) {
        want = A2TAPCTL_DRAIN_MAX;
    }
    if (want == 0u) {
        out_line(out, ctx, "drain: records=0");
        return 0;
    }
    n = a2f_guest_drain(g, g_recs, want);
    if (n < 0) {
        out_line(out, ctx, "a2tapctl: error: drain failed");
        return 4;
    }
    for (i = 0u; i < (uint32_t)n; i++) {
        p = 0u;
        line[0] = '\0';
        append(line, &p, "rec ");
        append_u32(line, &p, i);
        append(line, &p, " cycle=");
        append_u32(line, &p, g_recs[i].cycle);
        append(line, &p, " addr=");
        append_hex(line, &p, g_recs[i].address, 4u);
        append(line, &p, " data=");
        append_hex(line, &p, g_recs[i].data, 2u);
        append(line, &p, " flags=");
        append_hex(line, &p, g_recs[i].flags, 2u);
        out_line(out, ctx, line);
    }
    p = 0u;
    line[0] = '\0';
    append(line, &p, "drain: records=");
    append_u32(line, &p, (uint32_t)n);
    out_line(out, ctx, line);
    return 0;
}

int a2tapctl_main(int argc, char **argv, const a2f_guest_bus_t *bus,
                  a2tapctl_out_fn out, void *out_ctx)
{
    uint8_t slot = 4u;
    const char *cmd = NULL;
    const char *arg = NULL;
    a2f_guest_t g;
    int i;
    int rc;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            out_line(out, out_ctx, usage_text);
            return 0;
        } else if (strcmp(a, "-s") == 0) {
            uint32_t v;
            if (i + 1 >= argc || parse_u32(argv[i + 1], &v) != 0 || v > 7u) {
                out_line(out, out_ctx, "a2tapctl: error: -s needs 0..7");
                return 2;
            }
            slot = (uint8_t)v;
            i++;
        } else if (a[0] == '-') {
            out_line(out, out_ctx, "a2tapctl: error: unknown option");
            out_line(out, out_ctx, usage_text);
            return 2;
        } else if (cmd == NULL) {
            cmd = a;
        } else if (arg == NULL) {
            arg = a;
        } else {
            out_line(out, out_ctx, "a2tapctl: error: too many arguments");
            return 2;
        }
    }
    if (cmd == NULL) {
        out_line(out, out_ctx, usage_text);
        return 2;
    }

    rc = a2f_guest_init(&g, bus, slot);
    if (rc == A2F_GUEST_ERR_SLOT) {
        out_line(out, out_ctx, "a2tapctl: error: slot out of range");
        return 2;
    }
    if (rc != A2F_GUEST_OK) {
        out_line(out, out_ctx, "a2tapctl: error: no A2FPGA tap card (id != 0x54)");
        return 4;
    }

    if (strcmp(cmd, "status") == 0) {
        if (arg != NULL) {
            out_line(out, out_ctx, "a2tapctl: error: status takes no argument");
            return 2;
        }
        print_status(out, out_ctx, &g, slot);
        return 0;
    }
    if (strcmp(cmd, "arm") == 0) {
        return cmd_arm(out, out_ctx, &g, slot, arg);
    }
    if (strcmp(cmd, "reset") == 0) {
        if (arg != NULL) {
            out_line(out, out_ctx, "a2tapctl: error: reset takes no argument");
            return 2;
        }
        if (a2f_guest_reset(&g) != A2F_GUEST_OK) {
            out_line(out, out_ctx, "a2tapctl: error: reset failed");
            return 4;
        }
        out_line(out, out_ctx, "a2tapctl: reset");
        return 0;
    }
    if (strcmp(cmd, "clear-ovf") == 0) {
        if (arg != NULL) {
            out_line(out, out_ctx, "a2tapctl: error: clear-ovf takes no argument");
            return 2;
        }
        if (a2f_guest_clear_overflow(&g) != A2F_GUEST_OK) {
            out_line(out, out_ctx, "a2tapctl: error: clear failed");
            return 4;
        }
        out_line(out, out_ctx, "a2tapctl: overflow sticky cleared");
        return 0;
    }
    if (strcmp(cmd, "drain") == 0) {
        return cmd_drain(out, out_ctx, &g, arg);
    }

    out_line(out, out_ctx, "a2tapctl: error: unknown command");
    out_line(out, out_ctx, usage_text);
    return 2;
}

#ifdef A2TAPCTL_TARGET
/* ------------------------------------------------------------------ */
/* 65C02 target shim: direct volatile bus access + console output.     */
/* (Compile-checked with -DA2TAPCTL_TARGET; not part of the HOST tests.)*/
/* ------------------------------------------------------------------ */
#include <stdio.h>

static uint8_t target_peek(void *ctx, uint16_t addr)
{
    (void)ctx;
    return *(volatile uint8_t *)addr;
}

static void target_poke(void *ctx, uint16_t addr, uint8_t val)
{
    (void)ctx;
    *(volatile uint8_t *)addr = val;
}

static void target_out(void *ctx, const char *text)
{
    (void)ctx;
    puts(text);
}

int main(int argc, char **argv)
{
    a2f_guest_bus_t bus;
    bus.ctx = NULL;
    bus.peek = target_peek;
    bus.poke = target_poke;
    return a2tapctl_main(argc, argv, &bus, target_out, NULL);
}
#endif

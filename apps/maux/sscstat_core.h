/* sscstat_core.h -- pure-C 6551 ACIA decoder for sscstat(1) (A2-653).
 *
 * Register semantics only; no SDK calls, so gcc compiles and tests exactly
 * what the target builds (`gcc -std=c99 -Wall -Wextra -Werror -O2`).
 *
 * The 6551 has four registers, reached through the Super Serial Card's
 * $C088+slot*16 window: +0 data (RX read / TX write), +1 status, +2 command,
 * +3 control. net.c uses the same base arithmetic.
 */
#ifndef SSCSTAT_CORE_H
#define SSCSTAT_CORE_H

#include <stdio.h>
#include <string.h>

/* Status register bits (all eight are documented and unambiguous). */
#define SSC_ST_IRQ  0x80  /* IRQ pending (any enabled source) */
#define SSC_ST_DSR  0x40  /* Data Set Ready */
#define SSC_ST_DCD  0x20  /* Data Carrier Detect */
#define SSC_ST_TDRE 0x10  /* Transmit Data Register Empty */
#define SSC_ST_RDRF 0x08  /* Receive Data Register Full */
#define SSC_ST_OVRN 0x04  /* Receiver overrun (a byte was lost) */
#define SSC_ST_FRAM 0x02  /* Framing error */
#define SSC_ST_PERR 0x01  /* Parity error */

/* Command register bits 0-3. */
#define SSC_CMD_DTR  0x01  /* Data Terminal Ready (written true = asserted) */
#define SSC_CMD_RIE  0x02  /* Receiver interrupt enable */
#define SSC_CMD_TIE  0x04  /* Transmitter interrupt enable */
#define SSC_CMD_ECHO 0x08  /* Echo mode */

/* Control register baud select, bits 0-3. Index 0 selects the external 16x
 * clock (the card's on-board crystal divider is bypassed), which ssc_baud()
 * reports as 0. Rates are the standard 6551 values for a 1.8432 MHz clock. */
static inline unsigned long ssc_baud(unsigned ctrl)
{
    static const unsigned long rates[16] = {
        0UL, 50UL, 75UL, 110UL, 134UL, 150UL, 300UL, 600UL,
        1200UL, 1800UL, 2400UL, 3600UL, 4800UL, 7200UL, 9600UL, 19200UL
    };
    return rates[ctrl & 0x0Fu];
}

/* Data bits, control bits 6-5: 00=8, 01=7, 10=6, 11=5. */
static inline int ssc_word_bits(unsigned ctrl)
{
    switch ((ctrl >> 5) & 0x03u) {
    case 0:  return 8;
    case 1:  return 7;
    case 2:  return 6;
    default: return 5;
    }
}

/* Stop bits, control bit 7: 0=1, 1=2. */
static inline int ssc_stop_bits(unsigned ctrl)
{
    return (ctrl & 0x80u) ? 2 : 1;
}

/* Receiver clock source, control bit 4: 0=external 16x, 1=internal baud gen. */
static inline const char *ssc_clock_src(unsigned ctrl)
{
    return (ctrl & 0x10u) ? "internal" : "external";
}

/* Command-register parity, bits 7-5 (WDC 6551 datasheet table):
 *   000/001 parity disabled, 010/110 odd, 011/111 even, 100/101 reserved. */
static inline const char *ssc_parity(unsigned cmd)
{
    switch ((cmd >> 5) & 0x07u) {
    case 0: case 1: return "disabled";
    case 2: case 6: return "odd";
    case 3: case 7: return "even";
    default:        return "reserved";
    }
}

/* "19200 baud, 8 data bits, 1 stop bit, internal clock" (or "external 16x
 * clock" for baud index 0). Returns the length written, or 0 if cap is 0. */
static inline int ssc_fmt_control(unsigned ctrl, char *out, unsigned int cap)
{
    unsigned long b = ssc_baud(ctrl);
    int n;
    if (!out || cap == 0)
        return 0;
    if (b == 0)
        n = snprintf(out, cap, "external 16x clock, %d data bits, %d stop bit%s, %s clock",
                     ssc_word_bits(ctrl), ssc_stop_bits(ctrl),
                     ssc_stop_bits(ctrl) == 1 ? "" : "s", ssc_clock_src(ctrl));
    else
        n = snprintf(out, cap, "%lu baud, %d data bits, %d stop bit%s, %s clock",
                     b, ssc_word_bits(ctrl), ssc_stop_bits(ctrl),
                     ssc_stop_bits(ctrl) == 1 ? "" : "s", ssc_clock_src(ctrl));
    return n < 0 ? 0 : n;
}

/* "DTR asserted, RxIRQ off, TxIRQ off, echo off, parity disabled". The DTR
 * bit is active-low on the 6551, so a set bit means the line is asserted;
 * the printed form says asserted/not asserted rather than on/off. */
static inline int ssc_fmt_command(unsigned cmd, char *out, unsigned int cap)
{
    int n;
    if (!out || cap == 0)
        return 0;
    n = snprintf(out, cap, "DTR %s, RxIRQ %s, TxIRQ %s, echo %s, parity %s",
                 (cmd & SSC_CMD_DTR) ? "asserted" : "not asserted",
                 (cmd & SSC_CMD_RIE) ? "on" : "off",
                 (cmd & SSC_CMD_TIE) ? "on" : "off",
                 (cmd & SSC_CMD_ECHO) ? "on" : "off",
                 ssc_parity(cmd));
    return n < 0 ? 0 : n;
}

/* "IRQ DSR DCD TDRE RDRF OVRN FRAM PERR" for the bits that are set, or
 * "none" for a clear status register. */
static inline int ssc_fmt_status(unsigned st, char *out, unsigned int cap)
{
    static const struct { unsigned bit; const char *name; } bits[] = {
        { SSC_ST_IRQ, "IRQ" }, { SSC_ST_DSR, "DSR" }, { SSC_ST_DCD, "DCD" },
        { SSC_ST_TDRE, "TDRE" }, { SSC_ST_RDRF, "RDRF" }, { SSC_ST_OVRN, "OVRN" },
        { SSC_ST_FRAM, "FRAM" }, { SSC_ST_PERR, "PERR" }
    };
    unsigned int used = 0, i;
    if (!out || cap == 0)
        return 0;
    out[0] = '\0';
    for (i = 0; i < sizeof bits / sizeof bits[0]; i++) {
        int n;
        if (!(st & bits[i].bit))
            continue;
        n = snprintf(out + used, cap - used, "%s%s", used ? " " : "", bits[i].name);
        if (n < 0 || (unsigned int)n >= cap - used)
            break;
        used += (unsigned int)n;
    }
    if (used == 0)
        used = (unsigned int)snprintf(out, cap, "none");
    return (int)used;
}

/* ---- live-link safety (A2-654) ----
 *
 * The 6551 is not a passive device. Reading the receive-data register consumes
 * a pending byte and clears RDRF, and reading the status register clears the
 * IRQ flag. Slot 2 (and any slot the kernel picked) carries the maux gateway /
 * serial link, whose receiver is IRQ-driven (kernel maux patch 0005), so a
 * diagnostic that pokes those two offsets can steal a byte or make the ISR
 * miss an edge on the very link it is inspecting.
 *
 * The probe therefore goes through an accessor shim: the core asks for one
 * register offset at a time, and the default path requests only the two
 * side-effect-free registers (command and control). The host tests pass a
 * recorder as the accessor and assert exactly which offsets were touched.
 */

/* ACIA window offsets, named so a reader cannot mistake them. */
#define SSC_OFF_DATA    0   /* RXD -- destructive; never read by sscstat */
#define SSC_OFF_STATUS  1   /* reading clears the IRQ flag */
#define SSC_OFF_COMMAND 2   /* side-effect free */
#define SSC_OFF_CONTROL 3   /* side-effect free */

typedef unsigned char (*ssc_rd)(void *ctx, int off);
typedef int (*ssc_stats)(void *ctx, unsigned *irqs, unsigned *overruns, unsigned *drops);

struct ssc_probe {
    unsigned control, command;   /* always read (no side effects) */
    unsigned status;             /* valid only when have_status */
    int have_status;
    int have_stats;
    unsigned irqs, overruns, drops;
};

/* Read the two passive registers, optionally the status register, and always
 * the gateway counters. Never touches SSC_OFF_DATA. */
static inline void ssc_probe_run(ssc_rd rd, void *ctx, int read_status,
                                 ssc_stats st, void *stctx, struct ssc_probe *p)
{
    unsigned a = 0, b = 0, c = 0;

    p->have_status = 0;
    p->have_stats = 0;
    p->status = 0;
    p->irqs = p->overruns = p->drops = 0;
    p->control = rd(ctx, SSC_OFF_CONTROL);
    p->command = rd(ctx, SSC_OFF_COMMAND);
    if (read_status) {
        p->status = rd(ctx, SSC_OFF_STATUS);
        p->have_status = 1;
    }
    if (st && st(stctx, &a, &b, &c) == 0) {
        p->have_stats = 1;
        p->irqs = a;
        p->overruns = b;
        p->drops = c;
    }
}

/* A status-register read is only allowed with an explicit confirmation: the
 * gateway's ACIA slot is chosen by the kernel (net.c's serial_call(NET_INIT)
 * returns it) and is not exposed to userland, so sscstat cannot know whether
 * the slot in hand is the live link. */
static inline int ssc_status_allowed(int want_status, int force)
{
    return !want_status || force;
}

/* Parse one argument. Returns the number of argv entries consumed (1 or 2),
 * 0 when the argument is not an option, and -1 on an unknown or malformed
 * one. `next` is the following argv entry (or NULL). */
static inline int ssc_parse_arg(const char *arg, const char *next, int *slot,
                                int *want_status, int *force)
{
    if (strcmp(arg, "-s") == 0) {
        unsigned long v = 0;
        const char *p = next;
        if (!p || !*p)
            return -1;
        for (; *p; p++) {
            if (*p < '0' || *p > '9')
                return -1;
            v = v * 10UL + (unsigned long)(*p - '0');
            if (v > 7)
                return -1;
        }
        if (v < 1)
            return -1;
        *slot = (int)v;
        return 2;
    }
    if (strcmp(arg, "--raw-status") == 0) {
        *want_status = 1;
        return 1;
    }
    if (strcmp(arg, "--force") == 0) {
        *force = 1;
        return 1;
    }
    if (arg[0] == '-' && arg[1])
        return -1;
    return 0;
}

#endif /* SSCSTAT_CORE_H */

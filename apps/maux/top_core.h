/* top_core.h -- A2-1469: the pure core of `top -c`, the coprocessor and
 * expansion telemetry panel.
 *
 * Header-only and syscall-free (like tui_diff.h / cogsctl_core.h), so the
 * same code the 65C02 links is driven on the host by
 * apps/maux/top_core_host_test.c against mock SYS_KSTAT records and a
 * scripted cogs_async FIFO (scripts/test-top-coproc.py).
 *
 * Everything here is "display what the kernel can PROVE": the op-3 hardware
 * capability map (A2-1384), the op-0 system counters, the 60 Hz tick source
 * and, only when the map proves a CoGS, one STATUS ($01) transaction on the
 * owned async service. No probe touches a bus.
 *
 * The card fields are the ones cogsctl's status_line() parses (see
 * os/maux/direct/drv/cogs-abi.md and apps/maux/cogsctl.c): link, IPv4, RSSI,
 * heap KB and open sockets are mandatory; temperature (0.1 C), 5 V rail mV
 * and uptime seconds arrive as the firmware's reply grew 9 -> 11 -> 17 bytes,
 * so a short reply shows fewer fields instead of a wrong number.
 *
 * A2-1477: the Slots: row names the published classes with the compact
 * clean-room names from apps/maux/slot_sig.h (SLOT_SIG_HW_*), so the panel
 * and lsslot agree on what a card is called.
 */
#ifndef MAUX_TOP_CORE_H
#define MAUX_TOP_CORE_H

#include <stdio.h>
#include <string.h>

#include <cogs.h>
#include <kstat.h>

#include "slot_sig.h"

/* The CoGS STATUS transaction (cogsctl_core.h's COGS_OP_STATUS, repeated
 * here so top does not link the whole tool core for one byte). */
#define TOP_COGS_OP_STATUS   0x01
/* Long enough for a real 6551/FIFO round trip on a 1 MHz 6502, short enough
 * that `top -c` never feels stuck when a card is half-dead. */
#define TOP_COGS_TIMEOUT_MS  300u

enum {
    TOP_COGS_ABSENT = 0,    /* no card: the op-3 map says so, or ENODEV */
    TOP_COGS_BUSY,          /* the FIFO lease is held by another process */
    TOP_COGS_TIMEOUT,       /* lease held, but no terminal event in time */
    TOP_COGS_CARDERR,       /* the card refused STATUS with ERROR $93 */
    TOP_COGS_UNAVAIL,       /* transport failure / malformed reply */
    TOP_COGS_OK             /* a parsed STATUS reply */
};

struct top_cogs_status {
    unsigned char link;         /* 0 down, 1 joining, 2 up */
    unsigned char ip[4];
    int rssi;                   /* dBm, signed */
    unsigned heap_kb;
    unsigned sockets;
    int have_temp;
    int temp_dc;                /* 0.1 C, signed */
    int have_supply;
    unsigned supply_mv;
    int have_uptime;
    unsigned long uptime_s;
    unsigned card_err;          /* TOP_COGS_CARDERR: the card's own code */
};

/* ---- bounded string building ------------------------------------------- */

static inline unsigned top_cat(char *buf, unsigned cap, unsigned n, const char *s)
{
    if (n >= cap)
        n = cap ? cap - 1 : 0;
    while (n + 1 < cap && *s)
        buf[n++] = *s++;
    buf[n] = '\0';
    return n;
}

/* ---- STATUS ($01) parsing ---------------------------------------------- */

/* Parse a STATUS reply payload (the 9/11/17-byte shapes). 0, or -1 when the
 * reply is too short to trust. */
static inline int top_cogs_parse(const unsigned char *p, unsigned len,
                                 struct top_cogs_status *st)
{
    if (!p || !st || len < 9)
        return -1;
    st->link = p[0];
    st->ip[0] = p[1];
    st->ip[1] = p[2];
    st->ip[2] = p[3];
    st->ip[3] = p[4];
    st->rssi = (int)(signed char)p[5];
    st->heap_kb = (unsigned)p[6] | ((unsigned)p[7] << 8);
    st->sockets = p[8];
    st->have_temp = st->have_supply = st->have_uptime = 0;
    st->temp_dc = 0;
    st->supply_mv = 0;
    st->uptime_s = 0;
    st->card_err = 0;
    if (len >= 11) {
        st->have_temp = 1;
        st->temp_dc = (int)(short)((unsigned)p[9] | ((unsigned)p[10] << 8));
    }
    if (len >= 17) {
        st->have_supply = 1;
        st->supply_mv = (unsigned)p[11] | ((unsigned)p[12] << 8);
        st->have_uptime = 1;
        st->uptime_s = (unsigned long)((unsigned)p[13] | ((unsigned)p[14] << 8)) |
                       ((unsigned long)((unsigned)p[15] | ((unsigned)p[16] << 8)) << 16);
    }
    return 0;
}

/* Run one STATUS transaction on an already-open session and close nothing
 * (the caller owns the lease). Returns a TOP_COGS_* state; *st is valid only
 * for TOP_COGS_OK / TOP_COGS_CARDERR. `idle` (may be NULL) is called between
 * two empty polls so the target yields instead of spinning. */
static inline int top_cogs_probe(struct cogs_aq *aq, unsigned timeout_ms,
                                 void (*idle)(void *), void *idlectx,
                                 struct top_cogs_status *st)
{
    struct cogs_aq_event ev;
    unsigned spins = 0;

    if (st)
        memset(st, 0, sizeof *st);
    if (cogs_aq_submit(aq, TOP_COGS_OP_STATUS, TOP_COGS_OP_STATUS,
                       NULL, 0, timeout_ms) != 0)
        return TOP_COGS_UNAVAIL;
    for (;;) {
        int r = cogs_aq_poll(aq, &ev);

        if (r < 0)
            return TOP_COGS_UNAVAIL;
        if (r == 0) {
            if (++spins > 60000u)   /* a transport whose clock never moves */
                return TOP_COGS_UNAVAIL;
            if (idle)
                idle(idlectx);
            continue;
        }
        if (ev.kind == TOP_COGS_OP_STATUS) {
            if (top_cogs_parse(cogs_aq_payload(aq), ev.len, st) != 0)
                return TOP_COGS_UNAVAIL;
            return TOP_COGS_OK;
        }
        if (ev.kind == COGS_AQ_ERROR) {
            if (st)
                st->card_err = aq->card_err;
            return TOP_COGS_CARDERR;
        }
        if (ev.kind == COGS_AQ_TIMEOUT)
            return TOP_COGS_TIMEOUT;
        /* Any other event is not this transaction's: keep waiting. */
    }
}

/* ---- panel rows --------------------------------------------------------- */

static inline void top_caps_text(unsigned caps, char *out, unsigned cap)
{
    static const struct { unsigned bit; const char *name; } known[] = {
        { MAUX_CAP_SERIAL,   "serial" },
        { MAUX_CAP_MB,       "mb" },
        { MAUX_CAP_RAMWORKS, "ramworks" },
        { MAUX_CAP_COGS,     "cogs" },
        { MAUX_CAP_W5100,    "w5100" },
        { MAUX_CAP_NSC,      "nsc" }
    };
    unsigned i, n = 0;
    int first = 1;

    for (i = 0; i < sizeof known / sizeof known[0]; ++i) {
        if (!(caps & known[i].bit))
            continue;
        if (!first)
            n = top_cat(out, cap, n, ",");
        n = top_cat(out, cap, n, known[i].name);
        first = 0;
    }
    if (caps & ~(unsigned)0x3F) {
        char t[8];
        snprintf(t, sizeof t, "%s+%02x", first ? "" : ",", caps & ~(unsigned)0x3F);
        n = top_cat(out, cap, n, t);
        first = 0;
    }
    if (first)
        top_cat(out, cap, n, "none");
}

/* `HW   : v1 caps serial,ramworks,cogs,w5100 | drivers 3` */
static inline unsigned top_fmt_hw(char *buf, unsigned cap,
                                  const struct maux_kstat_hw *hw)
{
    char caps[40];

    if (!hw)
        return (unsigned)snprintf(buf, cap,
                                  "HW   : SYS_KSTAT op 3 unavailable (no hw map)");
    top_caps_text(hw->caps, caps, sizeof caps);
    return (unsigned)snprintf(buf, cap, "HW   : v%u caps %s | drivers %u",
                              (unsigned)hw->ver, caps, (unsigned)hw->drivers);
}

/* The compact clean-room name for a published slot class, or NULL when the
 * class is not in the table (the caller then prints c%02x). A2-1477. */
static inline const char *top_slot_class_name(unsigned cls)
{
    switch (cls) {
    case MAUX_HW_SLOT_COGS:  return SLOT_SIG_HW_COGS;
    case MAUX_HW_SLOT_W5100: return SLOT_SIG_HW_W5100;
    case MAUX_HW_SLOT_NSC:   return SLOT_SIG_HW_NSC;
    default:                 return 0;
    }
}

/* `Slots: 1:NSClock 4:A2CoGS 5:W5100`, or `Slots: (none published)` when no
 * resident driver named its slot.  The names are slot_sig.h's compact ones. */
static inline unsigned top_fmt_slots(char *buf, unsigned cap,
                                     const struct maux_kstat_hw *hw)
{
    unsigned n = (unsigned)snprintf(buf, cap, "Slots:");
    int any = 0, i;

    if (hw) {
        for (i = 0; i < MAUX_HW_SLOTS; ++i) {
            unsigned cls = hw->slots[i];
            const char *name;
            char t[24];

            if (cls == MAUX_HW_SLOT_NONE)
                continue;
            name = top_slot_class_name(cls);
            if (!name)
                snprintf(t, sizeof t, " %d:c%02x", i, cls);
            else
                snprintf(t, sizeof t, " %d:%s", i, name);
            n = top_cat(buf, cap, n, t);
            any = 1;
        }
    }
    if (!any)
        n = top_cat(buf, cap, n, " (none published)");
    return n;
}

/* `Mem  : RamWorks 48 banks | proc 12/34 (10 free, 2 cache) | pool 5/8 free` */
static inline unsigned top_fmt_mem(char *buf, unsigned cap,
                                   const struct maux_kstat_sys *sys)
{
    unsigned tot, used;

    if (!sys)
        return (unsigned)snprintf(buf, cap, "Mem  : SYS_KSTAT op 0 unavailable");
    tot = sys->banks_total > sys->pool_total
              ? (unsigned)(sys->banks_total - sys->pool_total) : 0;
    used = tot > (unsigned)sys->banks_free + (unsigned)sys->banks_lazy
               ? tot - (unsigned)sys->banks_free - (unsigned)sys->banks_lazy : 0;
    return (unsigned)snprintf(buf, cap,
                              "Mem  : RamWorks %u banks | proc %u/%u (%u free, %u cache) | pool %u/%u free",
                              (unsigned)sys->banks_total, used, tot,
                              (unsigned)sys->banks_free, (unsigned)sys->banks_lazy,
                              (unsigned)sys->pool_free, (unsigned)sys->pool_total);
}

/* `Timer: MB VIA (Mockingboard) 60 Hz` -- the 60 Hz tick source, which is
 * what a Mockingboard contributes to the machine. */
static inline unsigned top_fmt_timer(char *buf, unsigned cap, unsigned mode)
{
    const char *name = "unprobed";

    if (mode == 1)
        name = "mouse VIA";
    else if (mode == 2)
        name = "MB VIA (Mockingboard)";
    else if (mode == 3)
        name = "coop";
    return (unsigned)snprintf(buf, cap, "Timer: %s (60 Hz)", name);
}

/* `Net  : ssc yes | w5100 yes @5 | link irqs 10 rx 42 B ovr 0 drop 0`
 * link_state: 0 = SYS_NET stats read, 1 = inactive, 2 = unavailable. */
static inline unsigned top_fmt_net(char *buf, unsigned cap,
                                   const struct maux_kstat_hw *hw,
                                   int link_state, unsigned irqs,
                                   unsigned rx_avail, unsigned overruns,
                                   unsigned drops)
{
    int has_ssc = hw && maux_hw_has(hw, MAUX_CAP_SERIAL);
    int has_w5 = hw && maux_hw_has(hw, MAUX_CAP_W5100);
    unsigned n;

    n = (unsigned)snprintf(buf, cap, "Net  : ssc %s | w5100 %s",
                           has_ssc ? "yes" : "no", has_w5 ? "yes" : "no");
    if (has_w5) {
        int s = maux_hw_slot_of(hw, MAUX_HW_SLOT_W5100);
        char t[16];
        if (s > 0) {
            snprintf(t, sizeof t, " @%d", s);
            n = top_cat(buf, cap, n, t);
        }
    }
    if (link_state == 0) {
        char t[48];
        snprintf(t, sizeof t, " | link irqs %u rx %u B ovr %u drop %u",
                 irqs, rx_avail, overruns, drops);
        n = top_cat(buf, cap, n, t);
    } else {
        n = top_cat(buf, cap, n, link_state == 1 ? " | link inactive"
                                                 : " | link unavailable");
    }
    return n;
}

/* `CoGS : link up ip 192.0.2.23 rssi -52 dBm heap 212K sock 1`, or the clean
 * absent/busy/unavailable line. The optional telemetry (temperature, 5 V
 * rail, uptime) is a second row: the firmware's 17-byte reply cannot fit
 * 80 columns next to the mandatory fields (top_fmt_cogs_detail). */
static inline unsigned top_fmt_cogs(char *buf, unsigned cap, int state,
                                    const struct top_cogs_status *st)
{
    switch (state) {
    case TOP_COGS_ABSENT:
        return (unsigned)snprintf(buf, cap, "CoGS : absent (no A2CoGS card)");
    case TOP_COGS_BUSY:
        return (unsigned)snprintf(buf, cap,
                                  "CoGS : busy (FIFO leased by another process)");
    case TOP_COGS_TIMEOUT:
        return (unsigned)snprintf(buf, cap,
                                  "CoGS : unavailable (no STATUS reply in %u ms)",
                                  TOP_COGS_TIMEOUT_MS);
    case TOP_COGS_CARDERR:
        return (unsigned)snprintf(buf, cap, "CoGS : card refused STATUS (error %u)",
                                  st ? st->card_err : 0u);
    case TOP_COGS_UNAVAIL:
        return (unsigned)snprintf(buf, cap, "CoGS : unavailable (transport error)");
    case TOP_COGS_OK:
        break;
    default:
        return (unsigned)snprintf(buf, cap, "CoGS : unavailable");
    }
    if (!st)
        return (unsigned)snprintf(buf, cap, "CoGS : unavailable");
    return (unsigned)snprintf(buf, cap,
                              "CoGS : link %s ip %u.%u.%u.%u rssi %d dBm heap %uK sock %u",
                              st->link == 0 ? "down" : st->link == 1 ? "joining" :
                              st->link == 2 ? "up" : "?",
                              st->ip[0], st->ip[1], st->ip[2], st->ip[3],
                              st->rssi, st->heap_kb, st->sockets);
}

/* The OK card's second row: temperature, 5 V rail and uptime, only the ones
 * the reply actually carried. 0 when the reply had none. */
static inline unsigned top_fmt_cogs_detail(char *buf, unsigned cap,
                                           const struct top_cogs_status *st)
{
    unsigned n;

    if (!st || !(st->have_temp || st->have_supply || st->have_uptime))
        return 0;
    n = (unsigned)snprintf(buf, cap, "CoGS :");
    if (st->have_temp) {
        int t10 = st->temp_dc;
        char t[24];
        snprintf(t, sizeof t, " temp %s%d.%dC", t10 < 0 ? "-" : "",
                 (t10 < 0 ? -t10 : t10) / 10, (t10 < 0 ? -t10 : t10) % 10);
        n = top_cat(buf, cap, n, t);
    }
    if (st->have_supply) {
        char t[24];
        snprintf(t, sizeof t, " 5V %umV", st->supply_mv);
        n = top_cat(buf, cap, n, t);
    }
    if (st->have_uptime) {
        char t[24];
        snprintf(t, sizeof t, " up %lus", st->uptime_s);
        n = top_cat(buf, cap, n, t);
    }
    return n;
}

#endif /* MAUX_TOP_CORE_H */

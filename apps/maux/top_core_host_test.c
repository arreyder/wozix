/* Host fixture for top -c's pure core (apps/maux/top_core.h), A2-1469.
 *
 * Pure C, no card, no guest: the parse/format rows are checked against golden
 * strings, and top_cogs_probe() drives the real cogs_async service
 * (sdk/maux/common/cogs_async.c) over a scripted fake FIFO, exactly like
 * cogs_callers_host_test.c (A2-1397): the STATUS ($01) request the panel
 * sends, the 9/11/17-byte reply shapes, the deadline, ERROR, foreign-event
 * skipping, and the absent/busy lease failures the caller maps to its panel
 * line.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include -I apps/maux \
 *       apps/maux/top_core_host_test.c sdk/maux/common/cogs_async.c \
 *       sdk/maux/common/hwcap.c -o top_core_host_test
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <cogs.h>
#include <kstat.h>

#include "top_core.h"

/* sdk/maux/include/errno.h's non-cc65 arm addresses _errno directly. */
int _errno;

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond)
        printf("ok: %s\n", what);
    else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

/* ---- a scripted fake card FIFO ------------------------------------------ */

#define QMAX 4

struct frame {
    unsigned char op;
    unsigned char payload[COGS_AQ_FRAME_MAX];
    unsigned len;
};

struct fake {
    int lease;
    int lease_err;
    unsigned acq, rel;
    unsigned long clock;
    unsigned long step;
    struct frame q[QMAX];
    int qh, qn;
    struct frame sent[8];
    int sn;
};

static int fx_acquire(void *ctx)
{
    struct fake *f = (struct fake *)ctx;

    if (f->lease_err) {
        errno = f->lease_err;
        return -1;
    }
    if (f->lease) {
        errno = EBUSY;
        return -1;
    }
    f->lease = 1;
    ++f->acq;
    return 0;
}

static void fx_release(void *ctx)
{
    struct fake *f = (struct fake *)ctx;

    f->lease = 0;
    ++f->rel;
}

static int fx_send(void *ctx, const unsigned char *frame, unsigned len)
{
    struct fake *f = (struct fake *)ctx;

    if (f->sn < 8) {
        struct frame *s = &f->sent[f->sn++];
        s->op = frame[0];
        s->len = len >= 3 ? ((unsigned)frame[1] | ((unsigned)frame[2] << 8)) : 0;
        if (s->len > COGS_AQ_FRAME_MAX)
            s->len = COGS_AQ_FRAME_MAX;
        if (len > 3)
            memcpy(s->payload, frame + 3, s->len < len - 3 ? s->len : len - 3);
    }
    return 0;
}

static int fx_recv(void *ctx, unsigned char *payload, unsigned cap,
                   unsigned *len, unsigned char *op)
{
    struct fake *f = (struct fake *)ctx;
    struct frame *r;

    if (!f->qn)
        return 0;
    r = &f->q[f->qh];
    *op = r->op;
    *len = r->len;
    memcpy(payload, r->payload, r->len <= cap ? r->len : cap);
    f->qh = (f->qh + 1) % QMAX;
    --f->qn;
    return 1;
}

static unsigned long fx_now(void *ctx)
{
    struct fake *f = (struct fake *)ctx;

    f->clock += f->step;
    return f->clock;
}

static const struct cogs_aq_xport FX = {
    fx_acquire, fx_release, fx_send, fx_recv, fx_now
};

static void fx_push(struct fake *f, unsigned char op,
                    const unsigned char *p, unsigned n)
{
    struct frame *r;

    if (f->qn >= QMAX)
        return;
    r = &f->q[(f->qh + f->qn) % QMAX];
    r->op = op;
    r->len = n;
    if (n)
        memcpy(r->payload, p, n);
    ++f->qn;
}

static void fx_reset(struct fake *f)
{
    memset(f, 0, sizeof *f);
    /* A2-4146: 5 ticks (~83 ms) per poll keeps the two-poll foreign-event
     * case inside the 300 ms (18 tick) deadline after F1's tick conversion. */
    f->step = 5;
}

/* ---- the STATUS reply shapes -------------------------------------------- */

static void put_status(unsigned char *p, int full)
{
    /* link up, 192.0.2.23, rssi -52, heap 212 KB, 1 socket */
    p[0] = 2; p[1] = 192; p[2] = 0; p[3] = 2; p[4] = 23;
    p[5] = (unsigned char)(signed char)-52;
    p[6] = 212; p[7] = 0; p[8] = 1;
    if (full >= 11) {           /* temp 41.2 C */
        p[9] = (unsigned char)(412 & 0xFF);
        p[10] = (unsigned char)(412 >> 8);
    }
    if (full >= 17) {           /* supply 5012 mV, uptime 123 s */
        p[11] = (unsigned char)(5012 & 0xFF);
        p[12] = (unsigned char)(5012 >> 8);
        p[13] = 123; p[14] = 0; p[15] = 0; p[16] = 0;
    }
}

int main(void)
{
    struct fake f;
    struct cogs_aq aq;
    struct top_cogs_status st;
    char row[128];
    int n;

    /* ---- parse: the 9/11/17-byte shapes -------------------------------- */
    {
        unsigned char p[17];

        memset(p, 0, sizeof p);
        put_status(p, 9);
        check(top_cogs_parse(p, 9, &st) == 0, "parse: a 9-byte STATUS reply");
        check(st.link == 2 && st.ip[0] == 192 && st.ip[1] == 0 && st.ip[2] == 2 && st.ip[3] == 23 && st.rssi == -52 &&
              st.heap_kb == 212 && st.sockets == 1 && !st.have_temp &&
              !st.have_supply && !st.have_uptime,
              "parse: link/ip/rssi/heap/sockets, no optional fields");
        put_status(p, 11);
        check(top_cogs_parse(p, 11, &st) == 0 && st.have_temp &&
              st.temp_dc == 412 && !st.have_supply,
              "parse: an 11-byte reply adds temperature");
        put_status(p, 17);
        check(top_cogs_parse(p, 17, &st) == 0 && st.have_supply &&
              st.supply_mv == 5012 && st.have_uptime && st.uptime_s == 123,
              "parse: a 17-byte reply adds supply mV and uptime");
        p[9] = (unsigned char)((unsigned)(-35) & 0xFF);
        p[10] = 0xFF;
        check(top_cogs_parse(p, 11, &st) == 0 && st.temp_dc == -35,
              "parse: a negative temperature is signed");
        check(top_cogs_parse(p, 8, &st) == -1 && top_cogs_parse(NULL, 17, &st) == -1,
              "parse: a short reply is refused");
    }

    /* ---- format: the panel rows ---------------------------------------- */
    {
        struct maux_kstat_hw hw;
        struct maux_kstat_sys sys;

        memset(&hw, 0, sizeof hw);
        hw.ver = 1;
        hw.caps = MAUX_CAP_SERIAL | MAUX_CAP_RAMWORKS | MAUX_CAP_COGS | MAUX_CAP_W5100;
        hw.drivers = 2;
        hw.slots[4] = MAUX_HW_SLOT_COGS;
        hw.slots[5] = MAUX_HW_SLOT_W5100;
        n = (int)top_fmt_hw(row, sizeof row, &hw);
        check(n > 0 && strcmp(row, "HW   : v1 caps serial,ramworks,cogs,w5100 | drivers 2") == 0,
              "fmt hw: caps bitmask names and driver count");
        hw.caps = 0;
        hw.drivers = 0;
        top_fmt_hw(row, sizeof row, &hw);
        check(strcmp(row, "HW   : v1 caps none | drivers 0") == 0,
              "fmt hw: an empty capability map says none");
        top_fmt_hw(row, sizeof row, NULL);
        check(strcmp(row, "HW   : SYS_KSTAT op 3 unavailable (no hw map)") == 0,
              "fmt hw: an ENOSYS kernel degrades to one line");

        memset(&hw, 0, sizeof hw);
        hw.slots[1] = MAUX_HW_SLOT_NSC;
        hw.slots[4] = MAUX_HW_SLOT_COGS;
        hw.slots[5] = MAUX_HW_SLOT_W5100;
        top_fmt_slots(row, sizeof row, &hw);
        check(strcmp(row, "Slots: 1:NSClock 4:A2CoGS 5:W5100") == 0,
              "fmt slots: clean-room names by slot number (A2-1477)");
        hw.slots[3] = 9;            /* a class this SDK does not know */
        top_fmt_slots(row, sizeof row, &hw);
        check(strcmp(row, "Slots: 1:NSClock 3:c09 4:A2CoGS 5:W5100") == 0,
              "fmt slots: an unknown class is shown as hex, not guessed");
        memset(&hw, 0, sizeof hw);
        top_fmt_slots(row, sizeof row, &hw);
        check(strcmp(row, "Slots: (none published)") == 0,
              "fmt slots: no resident driver named a slot");
        top_fmt_slots(row, sizeof row, NULL);
        check(strcmp(row, "Slots: (none published)") == 0,
              "fmt slots: without the map nothing is claimed");

        memset(&sys, 0, sizeof sys);
        sys.banks_total = 48;
        sys.banks_free = 10;
        sys.banks_lazy = 2;
        sys.pool_total = 8;
        sys.pool_free = 5;
        top_fmt_mem(row, sizeof row, &sys);
        check(strcmp(row, "Mem  : RamWorks 48 banks | proc 28/40 (10 free, 2 cache) | pool 5/8 free") == 0,
              "fmt mem: RamWorks banks, ProcBanks used/free, DataPool free");
        top_fmt_mem(row, sizeof row, NULL);
        check(strcmp(row, "Mem  : SYS_KSTAT op 0 unavailable") == 0,
              "fmt mem: without op 0 it says so");

        top_fmt_timer(row, sizeof row, 2);
        check(strcmp(row, "Timer: MB VIA (Mockingboard) (60 Hz)") == 0,
              "fmt timer: the Mockingboard VIA is named");
        top_fmt_timer(row, sizeof row, 3);
        check(strcmp(row, "Timer: coop (60 Hz)") == 0, "fmt timer: coop");
        top_fmt_timer(row, sizeof row, 0);
        check(strcmp(row, "Timer: unprobed (60 Hz)") == 0, "fmt timer: unprobed");

        memset(&hw, 0, sizeof hw);
        hw.caps = MAUX_CAP_SERIAL | MAUX_CAP_W5100;
        hw.slots[5] = MAUX_HW_SLOT_W5100;
        top_fmt_net(row, sizeof row, &hw, 0, 10, 42, 1, 2);
        check(strcmp(row, "Net  : ssc yes | w5100 yes @5 | link irqs 10 rx 42 B ovr 1 drop 2") == 0,
              "fmt net: ssc, w5100 slot and the SYS_NET link counters");
        top_fmt_net(row, sizeof row, &hw, 1, 0, 0, 0, 0);
        check(strcmp(row, "Net  : ssc yes | w5100 yes @5 | link inactive") == 0,
              "fmt net: an inactive link says inactive");
        top_fmt_net(row, sizeof row, NULL, 2, 0, 0, 0, 0);
        check(strcmp(row, "Net  : ssc no | w5100 no | link unavailable") == 0,
              "fmt net: no map, no link");

        memset(&st, 0, sizeof st);
        top_fmt_cogs(row, sizeof row, TOP_COGS_ABSENT, &st);
        check(strcmp(row, "CoGS : absent (no A2CoGS card)") == 0,
              "fmt cogs: absent card");
        top_fmt_cogs(row, sizeof row, TOP_COGS_BUSY, &st);
        check(strcmp(row, "CoGS : busy (FIFO leased by another process)") == 0,
              "fmt cogs: busy lease");
        top_fmt_cogs(row, sizeof row, TOP_COGS_TIMEOUT, &st);
        check(strcmp(row, "CoGS : unavailable (no STATUS reply in 300 ms)") == 0,
              "fmt cogs: timeout");
        st.card_err = 13;
        top_fmt_cogs(row, sizeof row, TOP_COGS_CARDERR, &st);
        check(strcmp(row, "CoGS : card refused STATUS (error 13)") == 0,
              "fmt cogs: the card's own error code");
        top_fmt_cogs(row, sizeof row, TOP_COGS_UNAVAIL, &st);
        check(strcmp(row, "CoGS : unavailable (transport error)") == 0,
              "fmt cogs: transport error");

        memset(&st, 0, sizeof st);
        {
            unsigned char p[17];
            put_status(p, 17);
            top_cogs_parse(p, 17, &st);
        }
        top_fmt_cogs(row, sizeof row, TOP_COGS_OK, &st);
        check(strcmp(row,
                     "CoGS : link up ip 192.0.2.23 rssi -52 dBm heap 212K sock 1") == 0,
              "fmt cogs: the mandatory fields of a full STATUS reply");
        top_fmt_cogs_detail(row, sizeof row, &st);
        check(strcmp(row, "CoGS : temp 41.2C 5V 5012mV up 123s") == 0,
              "fmt cogs: the optional fields are their own row");
        {
            unsigned char zero[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
            top_cogs_parse(zero, 9, &st);
        }
        top_fmt_cogs(row, sizeof row, TOP_COGS_OK, &st);
        check(strcmp(row, "CoGS : link down ip 0.0.0.0 rssi 0 dBm heap 0K sock 0") == 0,
              "fmt cogs: a 9-byte reply shows only the mandatory fields");
        check(top_fmt_cogs_detail(row, sizeof row, &st) == 0,
              "fmt cogs: a 9-byte reply has no detail row");
        {
            unsigned char p[17];
            put_status(p, 11);
            p[9] = (unsigned char)((unsigned)(-35) & 0xFF);
            p[10] = 0xFF;
            top_cogs_parse(p, 11, &st);
        }
        top_fmt_cogs_detail(row, sizeof row, &st);
        check(strcmp(row, "CoGS : temp -3.5C") == 0,
              "fmt cogs: a negative temperature keeps its sign");
    }

    /* ---- probe: the real service over the fake FIFO --------------------- */
    {
        unsigned char p[17];

        /* present card: the STATUS reply is waiting */
        fx_reset(&f);
        put_status(p, 17);
        fx_push(&f, TOP_COGS_OP_STATUS, p, 17);
        memset(&aq, 0, sizeof aq);
        check(cogs_aq_open(&aq, &FX, &f) == 0, "probe: open takes the lease");
        check(top_cogs_probe(&aq, TOP_COGS_TIMEOUT_MS, NULL, NULL, &st) == TOP_COGS_OK,
              "probe: a waiting STATUS reply completes");
        check(st.link == 2 && st.heap_kb == 212 && st.temp_dc == 412 &&
              st.supply_mv == 5012 && st.uptime_s == 123,
              "probe: the parsed fields reach the caller");
        check(f.sent[0].op == TOP_COGS_OP_STATUS && f.sent[0].len == 0,
              "probe: one empty STATUS request went to the card");
        cogs_aq_close(&aq);
        check(f.rel == 1, "probe: close releases the lease exactly once");

        /* foreign events are skipped, not mistaken for the reply */
        fx_reset(&f);
        put_status(p, 9);
        {
            unsigned char junk[4] = { 0xAA, 0xBB, 0xCC, 0xDD };
            fx_push(&f, COGS_AQ_DATA, junk, 4);
        }
        fx_push(&f, TOP_COGS_OP_STATUS, p, 9);
        memset(&aq, 0, sizeof aq);
        check(cogs_aq_open(&aq, &FX, &f) == 0, "probe: open (foreign-event case)");
        check(top_cogs_probe(&aq, TOP_COGS_TIMEOUT_MS, NULL, NULL, &st) == TOP_COGS_OK &&
              aq.matches == 1 && aq.skipped == 0,
              "probe: a foreign DATA event is passed over, then the reply lands");
        cogs_aq_close(&aq);

        /* the card refuses: ERROR with a code */
        fx_reset(&f);
        {
            unsigned char err[2] = { 0xFF, 13 };
            fx_push(&f, COGS_AQ_ERROR, err, 2);
        }
        memset(&aq, 0, sizeof aq);
        check(cogs_aq_open(&aq, &FX, &f) == 0, "probe: open (card-error case)");
        check(top_cogs_probe(&aq, TOP_COGS_TIMEOUT_MS, NULL, NULL, &st) == TOP_COGS_CARDERR &&
              st.card_err == 13,
              "probe: ERROR $93 reports the card's code");
        cogs_aq_close(&aq);

        /* nothing comes back: the deadline ends the wait */
        fx_reset(&f);
        f.step = 400;               /* each now() jumps past the 300 ms deadline */
        memset(&aq, 0, sizeof aq);
        check(cogs_aq_open(&aq, &FX, &f) == 0, "probe: open (timeout case)");
        check(top_cogs_probe(&aq, TOP_COGS_TIMEOUT_MS, NULL, NULL, &st) == TOP_COGS_TIMEOUT,
              "probe: an empty FIFO times out instead of hanging");
        cogs_aq_close(&aq);

        /* a busy lease never reaches the card */
        fx_reset(&f);
        f.lease_err = EBUSY;
        memset(&aq, 0, sizeof aq);
        check(cogs_aq_open(&aq, &FX, &f) == -1 && errno == EBUSY,
              "probe: a busy lease reports EBUSY");
        check(f.sn == 0 && f.acq == 0, "probe: a busy lease sends nothing");

        /* a closed session refuses the submit cleanly */
        fx_reset(&f);
        memset(&aq, 0, sizeof aq);
        check(top_cogs_probe(&aq, TOP_COGS_TIMEOUT_MS, NULL, NULL, &st) == TOP_COGS_UNAVAIL,
              "probe: a closed session reports unavailable, not a hang");
    }

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}

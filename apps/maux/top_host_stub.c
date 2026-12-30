/* Host SDK stub for driving the real apps/maux/top.c in scripts/test-top-coproc.py
 * (A2-1469). NEVER linked into the guest: it exists so the `top -c` frame
 * builder -- option parsing, the panel rows, the absent/busy/timeout mapping
 * and the `-n 1` exit -- runs on the host against mock SYS_KSTAT records and
 * a scripted CoGS FIFO, with no card and no emulator.
 *
 * Scenario: TOP_HOST_SCENARIO=present|absent|busy|timeout|noop3
 *   present  op-3 map proves a CoGS and a 17-byte STATUS reply is waiting
 *   absent   op-3 map has no CoGS bit (the bus is never touched)
 *   busy     op-3 map proves a CoGS, the FIFO lease is held (EBUSY)
 *   timeout  op-3 map proves a CoGS, the FIFO is empty and its clock jumps
 *   noop3    op-3 ENOSYS, so top falls back to cogs_open_default's ENODEV
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux -idirafter sdk/maux/include \
 *       apps/maux/top.c apps/maux/top_host_stub.c sdk/maux/common/cogs_async.c \
 *       sdk/maux/common/hwcap.c -o top_host_fixture
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>
#include <maux.h>

/* ---- a scripted fake card FIFO (the cogs_callers_host_test shape) ------- */

#define QMAX 2

struct hst_frame {
    unsigned char op;
    unsigned char payload[COGS_AQ_FRAME_MAX];
    unsigned len;
};

struct hst_fake {
    int lease;
    unsigned long clock;
    unsigned long step;
    struct hst_frame q[QMAX];
    int qh, qn;
};

static struct hst_fake hst_f;

static int hst_acquire(void *ctx)
{
    struct hst_fake *f = (struct hst_fake *)ctx;

    if (f->lease) {
        errno = EBUSY;
        return -1;
    }
    f->lease = 1;
    return 0;
}

static void hst_release(void *ctx)
{
    ((struct hst_fake *)ctx)->lease = 0;
}

static int hst_send(void *ctx, const unsigned char *frame, unsigned len)
{
    (void)ctx;
    (void)frame;
    (void)len;
    return 0;
}

static int hst_recv(void *ctx, unsigned char *payload, unsigned cap,
                    unsigned *len, unsigned char *op)
{
    struct hst_fake *f = (struct hst_fake *)ctx;
    struct hst_frame *r;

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

static unsigned long hst_now(void *ctx)
{
    struct hst_fake *f = (struct hst_fake *)ctx;

    f->clock += f->step;
    return f->clock;
}

static const struct cogs_aq_xport HST_XPORT = {
    hst_acquire, hst_release, hst_send, hst_recv, hst_now
};

static const char *hst_scenario(void)
{
    const char *s = getenv("TOP_HOST_SCENARIO");

    return s ? s : "present";
}

/* ---- the mocked SDK surface --------------------------------------------- */

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    memset(out, 0, sizeof *out);
    out->ticks = 3600;
    out->idle_ticks = 1000;
    out->kern_ticks = 500;
    out->switches = 10;
    out->syscalls = 20;
    out->mli_reads = 3;
    out->mli_writes = 4;
    out->pipe_reads = 1;
    out->pipe_writes = 2;
    out->spawns = 5;
    out->forks = 1;
    out->timer_mode = 2;
    out->banks_total = 48;
    out->banks_free = 10;
    out->banks_lazy = 2;
    out->pool_total = 8;
    out->pool_free = 5;
    out->oft_used = 3;
    out->oft_max = 12;
    out->pipes_used = 1;
    out->pipes_max = 8;
    return 0;
}

int maux_kstat_mask(struct maux_kstat_mask *out)
{
    (void)out;
    errno = ENOSYS;
    return -1;
}

int maux_kstat_proc(unsigned char slot, struct maux_kstat_proc *out)
{
    (void)slot;
    (void)out;
    errno = ENOSYS;
    return -1;
}

int maux_pstat_cmd(unsigned char slot, char *buf, unsigned buflen)
{
    (void)slot;
    (void)buflen;
    buf[0] = '\0';
    return -1;
}

int maux_kstat_hw(struct maux_kstat_hw *out)
{
    const char *s = hst_scenario();

    if (strcmp(s, "noop3") == 0) {
        errno = ENOSYS;
        return -1;
    }
    memset(out, 0, sizeof *out);
    out->ver = MAUX_HW_VER;
    out->caps = MAUX_CAP_SERIAL | MAUX_CAP_MB | MAUX_CAP_RAMWORKS;
    out->banks = 48;
    out->timer_mode = 2;
    out->drivers = 0;
    if (strcmp(s, "absent") != 0) {
        out->caps |= MAUX_CAP_COGS | MAUX_CAP_W5100 | MAUX_CAP_NSC;
        out->drivers = 3;
        out->slots[4] = MAUX_HW_SLOT_COGS;
        out->slots[5] = MAUX_HW_SLOT_W5100;
        out->slots[7] = MAUX_HW_SLOT_NSC;
    }
    return 0;
}

int maux_tick(struct maux_tickinfo *out)
{
    out->mode = 2;
    out->ticks = 3600;
    return 0;
}

int maux_poll(unsigned char mask, unsigned long deadline)
{
    (void)mask;
    (void)deadline;
    return 0;
}

unsigned char maux_syscall(unsigned char call, void *parm)
{
    (void)call;
    (void)parm;
    return 0xE1;                    /* SYS_NET: inactive, the deterministic shape */
}

/* A2-1637: top reads its NI column through A2-1619's prio.c (a thin
 * SYS_CRED wrapper); linking the real prio.c would drag the whole syscall
 * layer into the fixture, so the fixture stubs the two entry points.  The
 * panel rows assert the PID/NI layout, not a specific nice value. */
int maux_getpriority(int pid)
{
    (void)pid;
    return 0;
}

int maux_setpriority(int pid, int nice)
{
    (void)pid;
    (void)nice;
    return 0;
}

unsigned maux_syscall_a(unsigned char call, void *parm)
{
    (void)call;
    (void)parm;
    return 0x100;                   /* no byte in the return */
}

/* The real cogs_open.c is LLVM-MOS-only (bus I/O); this is its host stand-in
 * with the same contract: 0 with an open session, or -1 with errno. */
int cogs_open_default(struct cogs_aq *aq, struct cogs_port *port,
                      unsigned char slot_hint)
{
    const char *s = hst_scenario();

    (void)port;
    (void)slot_hint;
    /* A2-1492: match the real cogs_open_default() fresh-session contract.
     * top.c keeps aq on the stack, so the stub must zero it before open. */
    memset(aq, 0, sizeof *aq);
    memset(&hst_f, 0, sizeof hst_f);
    hst_f.step = 10;
    if (strcmp(s, "absent") == 0 || strcmp(s, "noop3") == 0) {
        errno = ENODEV;
        return -1;
    }
    if (strcmp(s, "busy") == 0) {
        errno = EBUSY;
        return -1;
    }
    if (strcmp(s, "timeout") == 0) {
        hst_f.step = 400;           /* every now() jumps past the 300 ms deadline */
    } else {
        /* link up, 192.0.2.23, rssi -52, heap 212 KB, 1 socket,
         * 41.2 C, 5012 mV, 123 s -- the golden present-card reply. */
        struct hst_frame *r = &hst_f.q[0];
        unsigned char *p = r->payload;

        p[0] = 2; p[1] = 10; p[2] = 42; p[3] = 0; p[4] = 23;
        p[5] = (unsigned char)(signed char)-52;
        p[6] = 212; p[7] = 0; p[8] = 1;
        p[9] = (unsigned char)(412 & 0xFF);
        p[10] = (unsigned char)(412 >> 8);
        p[11] = (unsigned char)(5012 & 0xFF);
        p[12] = (unsigned char)(5012 >> 8);
        p[13] = 123; p[14] = 0; p[15] = 0; p[16] = 0;
        r->op = 0x01;
        r->len = 17;
        hst_f.qn = 1;
    }
    return cogs_aq_open(aq, &HST_XPORT, &hst_f);
}

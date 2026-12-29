/* A2-4120 host tests for cogs_port.c: F1 clock modes, F3 chunked receive
 * state machine (<=128 B per call, exact consumption, oversize drain), and
 * F4 PID-owned lease liveness/reclaim/ownership-verified unlink. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

int _errno;

static int checks, fails;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

/* ---- host card model --------------------------------------------------- */

static unsigned char host_tick_mode;
static unsigned long host_ticks;
static int host_tick_fail;

int maux_tick(struct maux_tickinfo *out)
{
    if (host_tick_fail)
        return -1;
    out->mode = host_tick_mode;
    out->ticks = host_ticks;
    return 0;
}

struct host_card {
    int present;
    unsigned char id;
    unsigned char version;
    unsigned char sync;
    int tx_ready;
    unsigned char rx[4096];
    unsigned rx_pos;
    unsigned rx_len;
    unsigned rx_latched;
    unsigned char tx[4096];
    unsigned tx_len;
    int pending_flush;
    int rx_reads;
    int tx_writes;
};

static struct host_card host_cards[8];

unsigned char cogs_port_host_rd(unsigned char slot, unsigned char reg)
{
    struct host_card *c;
    if (slot < 1 || slot > 7)
        return 0xFF;
    c = &host_cards[slot];
    if (!c->present)
        return 0xFF;
    switch (reg) {
    case 1: /* STATUS */
        return (unsigned char)((c->rx_len ? 0x80 : 0) |
                               (c->tx_ready ? 0x40 : 0));
    case 2: /* RXLO: latch count */
        c->rx_latched = c->rx_len;
        return (unsigned char)(c->rx_latched & 0xFF);
    case 3: /* RXHI */
        return (unsigned char)((c->rx_latched >> 8) & 0xFF);
    case 0: { /* DATA: pop */
        unsigned char b = 0;
        if (c->rx_len) {
            b = c->rx[c->rx_pos++];
            c->rx_len--;
        }
        c->rx_reads++;
        return b;
    }
    case 5: /* ID */
        return c->id;
    case 6: /* VERSION */
        return c->version;
    case 10: /* SYNC */
        return c->sync;
    default:
        return 0;
    }
}

void cogs_port_host_wr(unsigned char slot, unsigned char reg, unsigned char v)
{
    struct host_card *c;
    if (slot < 1 || slot > 7)
        return;
    c = &host_cards[slot];
    if (!c->present)
        return;
    if (reg == 0) {
        if (c->tx_len < sizeof c->tx)
            c->tx[c->tx_len++] = v;
        c->tx_writes++;
    } else if (reg == 4) { /* CONTROL */
        if (v == 0x08) {
            c->pending_flush = 1;
        } else if (v == 0x04) {
            if (c->pending_flush)
                c->sync++;
            c->pending_flush = 0;
            c->rx_pos = 0;
            c->rx_len = 0;
            c->rx_latched = 0;
            c->tx_len = 0;
            c->tx_writes = 0;
        }
    }
}

static void host_reset(void)
{
    memset(host_cards, 0, sizeof host_cards);
    host_cards[1].present = 1;
    host_cards[1].id = 0xA2;
    host_cards[1].version = 4;
    host_cards[1].tx_ready = 1;
    host_tick_mode = 1;
    host_ticks = 0;
    host_tick_fail = 0;
}

static void host_push_rx(unsigned char slot, const void *data, unsigned n)
{
    struct host_card *c = &host_cards[slot];
    const unsigned char *p = data;
    unsigned i;
    for (i = 0; i < n && c->rx_pos + c->rx_len < sizeof c->rx; i++)
        c->rx[c->rx_pos + c->rx_len++] = p[i];
}

/* ---- host PID liveness seam ------------------------------------------- */

static int host_dead_pids[8], host_dead_n;

static void host_dead_pid(int pid)
{
    if (host_dead_n < 8)
        host_dead_pids[host_dead_n++] = pid;
}

int cogs_port_host_pid_live(int pid)
{
    int i;
    for (i = 0; i < host_dead_n; i++)
        if (host_dead_pids[i] == pid)
            return 0;
    return pid > 0;
}

/* ---- file helpers ------------------------------------------------------ */

static char host_tmp[] = "/tmp/wozix-4120-port-XXXXXX";
static char lease_path[PATH_MAX];
static char rlk_path[PATH_MAX];

static int write_text(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t n = strlen(s);
    if (fd < 0)
        return -1;
    if (write(fd, s, n) != (ssize_t)n) {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static int read_text(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    ssize_t n;
    if (fd < 0)
        return -1;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return (int)n;
}

static int file_exists(const char *path)
{
    return access(path, F_OK) == 0;
}

static int text_is_pid(const char *path, int pid)
{
    char buf[32];
    char want[32];
    snprintf(want, sizeof want, "%d\n", pid);
    if (read_text(path, buf, sizeof buf) < 0)
        return 0;
    return strcmp(buf, want) == 0;
}

static void clean_lease_files(void)
{
    unlink(lease_path);
    unlink(rlk_path);
}

/* ---- F1: raw 32-bit ticks and timer-mode validity ---------------------- */

static void test_clock_modes(void)
{
    const struct cogs_aq_xport *x = cogs_port_xport_default();
    unsigned char mode;
    int bad_ok = 1, good_ok = 1;

    check(x != 0 && x->now != 0, "default xport has now()");
    host_reset();
    host_ticks = 0x92345678UL;
    for (mode = 0; mode < 4; mode++) {
        unsigned long got;
        host_tick_mode = mode;
        host_tick_fail = 0;
        got = x->now(0);
        if (mode == 1 || mode == 2) {
            if (got != 0x92345678UL)
                good_ok = 0;
        } else {
            if (got != COGS_AQ_CLOCK_BAD)
                bad_ok = 0;
        }
    }
    check(good_ok, "clock: mouse/MB modes return raw 32-bit ticks");
    check(bad_ok, "clock: unprobed/coop modes report COGS_AQ_CLOCK_BAD");
    host_tick_mode = 1;
    host_tick_fail = 1;
    check(x->now(0) == COGS_AQ_CLOCK_BAD,
          "clock: maux_tick failure reports COGS_AQ_CLOCK_BAD");
    host_tick_fail = 0;
    host_ticks = 0xFFFFFFFFUL;
    check(x->now(0) == 0xFFFFFFFEUL,
          "clock: valid 0xFFFFFFFF tick is clamped off the BAD sentinel");
}

/* ---- F4: PID lease liveness, reclaim, ownership unlink ----------------- */

static void test_lease_rules(void)
{
    struct cogs_port p, p2;
    const struct cogs_aq_xport *x = cogs_port_xport_default();
    int self = (int)getpid();
    int r;

    host_reset();
    clean_lease_files();
    memset(&p, 0, sizeof p);
    p.lease = lease_path;
    check(cogs_port_bind(&p, 1) == 0, "lease: bind slot 1");
    check(x->acquire(&p) == 0, "lease: fresh acquire");
    check(text_is_pid(lease_path, self), "lease: file records our pid");
    check(!file_exists(rlk_path), "lease: reclaim lock removed on acquire");
    x->release(&p);
    check(!file_exists(lease_path), "lease: release unlinks our own file");

    /* Closed stdin makes open() return fd 0; that must still be a valid lock
     * fd, not misread as contention. */
    {
        int saved0 = dup(0);
        check(saved0 >= 0, "lease: dup stdin before fd 0 test");
        if (saved0 >= 0) {
            close(0);
            r = x->acquire(&p);
            check(r == 0 && text_is_pid(lease_path, self),
                  "lease: acquired lock works when open() returns fd 0");
            x->release(&p);
            check(!file_exists(lease_path), "lease: fd 0 lease released");
            dup2(saved0, 0);
            close(saved0);
        }
    }

    /* A failed pid write must not leave a 0-byte .rlk that looks like live
     * contention forever. RLIMIT_FSIZE=0 makes the regular-file write fail. */
    {
        struct rlimit oldlim, zlim;
        void (*oldh)(int) = signal(SIGXFSZ, SIG_IGN);
        int lim_ok = 0;
        clean_lease_files();
        if (getrlimit(RLIMIT_FSIZE, &oldlim) == 0) {
            zlim = oldlim;
            zlim.rlim_cur = 0;
            if (setrlimit(RLIMIT_FSIZE, &zlim) == 0) {
                lim_ok = 1;
                errno = 0;
                r = x->acquire(&p);
                check(r == -1 && errno == EFBIG,
                      "lease: failed lock-pid write propagates EFBIG");
                check(!file_exists(rlk_path),
                      "lease: failed lock-pid write unlinks empty .rlk");
                check(!file_exists(lease_path),
                      "lease: failed lock-pid write creates no lease file");
                setrlimit(RLIMIT_FSIZE, &oldlim);
            }
        }
        check(lim_ok, "lease: RLIMIT_FSIZE fault-injection available");
        if (oldh != SIG_ERR)
            signal(SIGXFSZ, oldh);
        clean_lease_files();
    }

    /* Live foreign owner -> EBUSY, untouched. */
    write_text(lease_path, "4242\n");
    r = x->acquire(&p);
    check(r == -1 && errno == EBUSY, "lease: live foreign pid -> EBUSY");
    check(text_is_pid(lease_path, 4242), "lease: live foreign lease untouched");
    check(!file_exists(rlk_path), "lease: no reclaim lock left after EBUSY");

    /* Dead foreign owner -> reclaim. */
    host_dead_pid(4242);
    r = x->acquire(&p);
    check(r == 0, "lease: dead foreign pid reclaimed");
    check(text_is_pid(lease_path, self), "lease: reclaimed file records our pid");
    check(!file_exists(rlk_path), "lease: reclaim lock removed after reclaim");

    /* A second acquire in the process that holds the lease is EBUSY (cogs.h:
     * one session owns the FIFOs), even though the file records our pid. */
    r = x->acquire(&p);
    check(r == -1 && errno == EBUSY, "lease: same-process second open -> EBUSY");
    check(text_is_pid(lease_path, self), "lease: EBUSY leaves our lease intact");
    x->release(&p);

    /* Foreign owner must not be unlinked by release. */
    write_text(lease_path, "4242\n");
    memset(&p2, 0, sizeof p2);
    p2.lease = lease_path;
    check(cogs_port_bind(&p2, 1) == 0, "lease: bind second port handle");
    x->release(&p2);
    check(file_exists(lease_path) && text_is_pid(lease_path, 4242),
          "lease: release never unlinks a foreign owner's file");
    clean_lease_files();

    /* Live reclaim lock blocks even with no lease file, untouched. */
    write_text(rlk_path, "5000\n");
    r = x->acquire(&p);
    check(r == -1 && errno == EBUSY, "lease: live reclaim lock -> EBUSY");
    check(text_is_pid(rlk_path, 5000), "lease: live reclaim lock untouched");
    /* Dead reclaim lock breaks and lock file is cleaned. */
    host_dead_pid(4243);
    write_text(rlk_path, "4243\n");
    r = x->acquire(&p);
    check(r == 0, "lease: dead reclaim lock broken");
    check(!file_exists(rlk_path), "lease: broken reclaim lock unlinked");
    x->release(&p);

    /* Empty lease file is stale and reclaimable. */
    write_text(lease_path, "");
    r = x->acquire(&p);
    check(r == 0 && text_is_pid(lease_path, self),
          "lease: empty stale lease reclaimed");
    x->release(&p);

    /* break_lease escape hatch. */
    write_text(lease_path, "4242\n");
    check(cogs_port_break_lease(&p) == 0 && !file_exists(lease_path),
          "lease: break_lease unlinks explicit lease path");
    clean_lease_files();
}

/* ---- F3/F4: send flush + status + resumable receive -------------------- */

static void test_send_and_recv(void)
{
    struct cogs_port p;
    const struct cogs_aq_xport *x = cogs_port_xport_default();
    unsigned char frame[6] = { 0x20, 0x03, 0x00, 0x00, 0x01, 0x02 };
    static unsigned char payload[1028];
    static unsigned char big[300];
    unsigned char out[1100];
    unsigned char hdr[3];
    unsigned char op;
    unsigned char zero[3] = { COGS_AQ_HTTP_DONE, 0, 0 };
    unsigned i;
    unsigned char sync0;
    int polls, r;

    host_reset();
    clean_lease_files();
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (unsigned char)((i * 7u + 3u) & 0xFF);
    for (i = 0; i < sizeof big; i++)
        big[i] = (unsigned char)(0xA5u ^ i);
    memset(&p, 0, sizeof p);
    p.lease = lease_path;
    check(cogs_port_bind(&p, 1) == 0, "recv: bind slot 1");
    check(x->acquire(&p) == 0, "recv: acquire lease");

    /* F4/F3 send path: first send flushes parser, then bursts constant-address
     * writes; status without TX room fails EBUSY and forces resync. */
    sync0 = host_cards[1].sync;
    host_cards[1].tx_ready = 0;
    r = x->send(&p, frame, sizeof frame);
    check(r == -1 && errno == EBUSY, "send: STATUS without TX -> EBUSY");
    check(host_cards[1].sync == (unsigned char)(sync0 + 1),
          "send: no-TX failure still performed initial flush");
    check(!p.clean, "send: no-TX failure clears clean flag");
    host_cards[1].tx_ready = 1;
    r = x->send(&p, frame, sizeof frame);
    check(r == 0, "send: retry succeeds");
    check(host_cards[1].sync == (unsigned char)(sync0 + 2),
          "send: retry flushed parser after failure");
    check(host_cards[1].tx_len == sizeof frame &&
              memcmp(host_cards[1].tx, frame, sizeof frame) == 0,
          "send: whole frame written in order");
    sync0 = host_cards[1].sync;
    check(x->send(&p, frame, sizeof frame) == 0 &&
              host_cards[1].sync == sync0,
          "send: clean session does not flush again");

    /* 1,028-byte frame: each port_recv call reads at most 128 bytes and
     * preserves state across calls until complete. */
    hdr[0] = COGS_AQ_DATA;
    hdr[1] = (unsigned char)(sizeof payload & 0xFF);
    hdr[2] = (unsigned char)((sizeof payload >> 8) & 0xFF);
    host_push_rx(1, hdr, 3);
    host_push_rx(1, payload, sizeof payload);
    host_cards[1].rx_reads = 0;
    polls = 0;
    for (;;) {
        int before = host_cards[1].rx_reads;
        unsigned got_len = 0;
        r = x->recv(&p, out, sizeof out, &got_len, &op);
        polls++;
        check(host_cards[1].rx_reads - before <= 128,
              "recv: each call pops at most 128 bytes");
        if (r == 1) {
            check(got_len == sizeof payload,
                  "recv: resumed 1,028-byte frame reports full length");
            check(op == COGS_AQ_DATA &&
                      memcmp(out, payload, sizeof payload) == 0,
                  "recv: resumed 1,028-byte payload intact");
            break;
        }
        check(r == 0 && polls < 20, "recv: chunked frame not complete yet");
        if (polls >= 20)
            break;
    }
    check(polls >= 9, "recv: 1,028-byte frame took >=9 bounded polls");
    check(host_cards[1].rx_reads == (int)(3 + sizeof payload),
          "recv: exactly header+payload bytes popped (no dummy DATA reads)");
    {
        unsigned got_len = 0;
        r = x->recv(&p, out, sizeof out, &got_len, &op);
        check(r == 0 && got_len == 0,
          "recv: empty FIFO returns 0");
    }

    /* Partial header resumes across calls. */
    hdr[0] = 0x91;
    hdr[1] = 4;
    hdr[2] = 0;
    host_push_rx(1, hdr, 2);
    {
        unsigned got_len = 0;
        r = x->recv(&p, out, sizeof out, &got_len, &op);
        check(r == 0, "recv: partial header waits for more bytes");
    }
    host_push_rx(1, hdr + 2, 1);
    host_push_rx(1, "ABCD", 4);
    {
        unsigned got_len = 0;
        r = x->recv(&p, out, sizeof out, &got_len, &op);
        check(r == 1 && op == 0x91 && got_len == 4 &&
                  memcmp(out, "ABCD", 4) == 0,
              "recv: partial header resumed and delivered payload");
    }

    /* Zero-length frame followed by another frame. */
    host_push_rx(1, zero, 3);
    {
        unsigned got_len = 99;
        r = x->recv(&p, out, sizeof out, &got_len, &op);
        check(r == 1 && op == COGS_AQ_HTTP_DONE && got_len == 0,
              "recv: zero-length frame completes immediately");
    }

    /* Oversize relative to caller cap: deliver actual length, cap copy at
     * cap, consume/drain the rest without truncating the reported length. */
    hdr[0] = COGS_AQ_DATA;
    hdr[1] = (unsigned char)(sizeof big & 0xFF);
    hdr[2] = (unsigned char)((sizeof big >> 8) & 0xFF);
    host_push_rx(1, hdr, 3);
    host_push_rx(1, big, sizeof big);
    {
        unsigned got_len = 0;
        int before;
        polls = 0;
        for (;;) {
            before = host_cards[1].rx_reads;
            r = x->recv(&p, out, 100, &got_len, &op);
            polls++;
            check(host_cards[1].rx_reads - before <= 128,
                  "recv: oversize poll pops at most 128 bytes");
            if (r == 1)
                break;
            if (polls == 1) {
                unsigned tx_before = host_cards[1].tx_len;
                int sync_before = (int)host_cards[1].sync;
                check(got_len != 0,
                      "recv: incomplete frame reports partial progress");
                check(x->send(&p, frame, sizeof frame) == -1 && errno == EBUSY,
                      "recv: send during partial RX frame -> EBUSY");
                check(host_cards[1].tx_len == tx_before &&
                          (int)host_cards[1].sync == sync_before,
                      "recv: rejected send leaves TX FIFO/flush untouched");
            }
            check(r == 0 && polls < 10, "recv: oversize frame still draining");
            if (polls >= 10)
                break;
        }
        check(r == 1 && op == COGS_AQ_DATA && got_len == sizeof big,
              "recv: oversize frame reports true length");
        check(memcmp(out, big, 100) == 0,
              "recv: oversize frame keeps the capped prefix intact");
        check(x->recv(&p, out, 100, &got_len, &op) == 0 &&
                  host_cards[1].rx_len == 0,
              "recv: oversize frame fully drained from FIFO");
    }

    x->release(&p);
    check(!file_exists(lease_path), "recv: release unlinked lease");
    clean_lease_files();
}

int main(void)
{
    if (!mkdtemp(host_tmp)) {
        printf("FAIL: mkdtemp\n");
        return 1;
    }
    snprintf(lease_path, sizeof lease_path, "%s/cogs.lck", host_tmp);
    snprintf(rlk_path, sizeof rlk_path, "%s/cogs.lck.rlk", host_tmp);

    test_clock_modes();
    test_lease_rules();
    test_send_and_recv();

    clean_lease_files();
    rmdir(host_tmp);
    printf("cogs_port: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

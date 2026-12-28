/* A2-3696: Slot-1 WPU streaming + fd-held lease. See wpu_slot1_stream.h
 * and docs/architecture/slot1-wpu-streaming-ownership.md (A2-3687 RFC).
 * 0 kernel bytes: open(O_EXCL)/read/write/close/unlink/kill/getpid,
 * SYS_KSTAT op-2 liveness, and the firmware CTRL.RESET semantics. */
#ifdef WPU_S1_HOST_TEST
#define _POSIX_C_SOURCE 200809L   /* host build uses host POSIX headers */
#include <limits.h>
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif
#endif
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <signal.h>
#ifndef WPU_S1_HOST_TEST
#include <kstat.h>
#include "internal.h"
#endif

#include <wpu_slot1_stream.h>
#include "wpu_gate.h"

#ifndef WPU_S1_HOST_TEST
/* Memory-mapped Slot-1 window: every STATUS/DATA access must reach the
 * bus, so each access is a volatile load/store (LLVM-MOS LTO otherwise
 * hoists the bounded STATUS poll's load out of the loop, turning every
 * START into a synthetic timeout). */
#define S1_REG(reg) (*(volatile uint8_t *)(0xC090u + (reg)))
static uint8_t s1_rd(unsigned reg) { return S1_REG(reg); }
static void s1_wr(unsigned reg, uint8_t v) { S1_REG(reg) = v; }
#else
static uint8_t s1_rd(unsigned reg) { return wpu_s1s_reg_read(reg); }
static void s1_wr(unsigned reg, uint8_t v) { wpu_s1s_reg_write(reg, v); }
#endif

#ifdef WPU_S1_HOST_TEST
static const char *s1_lease_path = "/var/run/wpu-stream.lck";
void wpu_s1_stream_set_lease_path(const char *path) { s1_lease_path = path; }
#define S1_LEASE_PATH s1_lease_path
#else
#define S1_LEASE_PATH "/var/run/wpu-stream.lck"
#endif

int wpu_s1_stream_trace(void)
{
    const char *v = getenv("WOZIX_OFFLOAD_TRACE");
    return v && v[0] == '1' && v[1] == '\0';
}

/* --- liveness: SYS_KSTAT op-2 mask (permission-free), kill fallback --- */
static int s1_pid_live_default(int pid)
{
#ifdef WPU_S1_HOST_TEST
    if (pid <= 0)
        return 0;
    if (kill((pid_t)pid, 0) == 0)
        return 1;
    return errno != ESRCH;
#else
    struct maux_kstat_mask mask;

    if (pid <= 0 || pid > 255)
        return 0;
    if (maux_kstat_mask(&mask) == 0)
        return maux_kstat_live(&mask, pid) ? 1 : 0;
    /* Mask unavailable (old kernel): fall back to SYS_KILL(pid,0). The
     * kernel returns ERR_SRCH (0xE7) only for unused/zombie/out-of-range
     * slots; ERR_INVAL (0xE1, root-tier refusal) and any other failure are
     * live (conservative), so compare the raw syscall error to 0xE7.  Call
     * the syscall directly to keep sha256sum from pulling the kill wrapper
     * into its tight soft-stack headroom. */
    {
        unsigned char p[2];
        unsigned r;
        p[0] = (unsigned char)pid;
        p[1] = 0;
        r = maux_syscall_a(SYS_KILL, p);
        if (!(r & 0x100))
            return 1;
        return (unsigned char)r != 0xE7u;
    }
#endif
}
#ifdef WPU_S1_HOST_TEST
static wpu_s1_pid_live_fn s1_pid_live = s1_pid_live_default;
void wpu_s1_stream_set_pid_live(wpu_s1_pid_live_fn fn)
{
    s1_pid_live = fn ? fn : s1_pid_live_default;
}
#define S1_PID_LIVE(pid) (s1_pid_live(pid))
#else
#define S1_PID_LIVE(pid) s1_pid_live_default(pid)
#endif

static int s1_self_pid(void) { return (int)getpid(); }

/* A2-3755 fork guard: a context inherited across fork() belongs to
 * the parent pid recorded at init.  Foreign pids are rejected
 * without touching hardware, the gate, or the lease fd/path. */
static int s1_ctx_foreign(int owner_pid)
{
    return owner_pid > 0 && owner_pid != s1_self_pid();
}

/* --- fd-held lease (RFC section 3) --- */
/* Acquire outcomes: 1 = acquired fresh, 2 = acquired by reclaiming a
 * stale owner's lease (caller must CTRL.RESET before first START),
 * 0 = live contention, -1 = other failure (treat as contention). */
/* Shared small scratch: read/write are sequential on one thread and the
 * host tests fork processes (no threads), so one buffer in .bss avoids
 * LLVM-MOS soft-stack array prologues in both hot lease helpers.  The
 * guest branch keeps the call results in .bss too so no live imaginary
 * register has to be saved across open/read/close. */
#ifdef WPU_S1_HOST_TEST
static char s1_pidbuf[16];
static wpu_s1_test_hook_fn s1_test_hook;
static void s1_test_phase(int phase)
{
    if (s1_test_hook)
        s1_test_hook(phase);
}
void wpu_s1_stream_set_test_hook(wpu_s1_test_hook_fn fn)
{
    s1_test_hook = fn;
}
#define S1_TEST_PHASE(phase) s1_test_phase(phase)
#else
static char s1_pidbuf[8];
static int s1_pidfd, s1_pidn;
#define S1_TEST_PHASE(phase) ((void)0)
#endif

/* Read an owner pid from path: >0 pid, 0 for a present but empty file
 * (owner killed between create and pid write), -1 for an open/read/format
 * failure.  Existing leases/locks with -1 are CONTENTION, never stale. */
static int s1_lease_read_pid_at(const char *path)
{
#ifdef WPU_S1_HOST_TEST
    int fd = open(path, O_RDONLY);
    ssize_t n;
    int v = 0, i;
    if (fd < 0)
        return -1;
    n = read(fd, s1_pidbuf, sizeof s1_pidbuf - 1);
    close(fd);
    if (n < 0)
        return -1;
    if (n == 0)
        return 0;
    s1_pidbuf[n] = '\0';
    for (i = 0; s1_pidbuf[i] >= '0' && s1_pidbuf[i] <= '9'; i++)
        v = v * 10 + (s1_pidbuf[i] - '0');
    if (i == 0 || v == 0)
        return -1;
    return v;
#else
    int i;
    unsigned char v = 0;
    s1_pidfd = open(path, O_RDONLY);
    if (s1_pidfd < 0)
        return -1;
    s1_pidn = (int)read(s1_pidfd, s1_pidbuf, sizeof s1_pidbuf - 1);
    close(s1_pidfd);
    if (s1_pidn < 0 || s1_pidn > 4)
        return -1;
    if (s1_pidn == 0)
        return 0;
    s1_pidbuf[s1_pidn] = '\0';
    for (i = 0; i < 3; i++) {
        unsigned char c = (unsigned char)s1_pidbuf[i];
        if (c < '0' || c > '9')
            break;
        if (v > 25 || (v == 25 && (unsigned char)(c - '0') > 5))
            return -1;
        v = (unsigned char)(v * 10 + (unsigned char)(c - '0'));
    }
    if (i == 0 || v == 0)
        return -1;
    return (int)v;
#endif
}

static int s1_lease_write_pid(int fd, int pid)
{
    int n = 0, i;
#ifdef WPU_S1_HOST_TEST
    int rn = 0;
    if (pid <= 0)
        pid = 1;
    while (pid > 0 && rn < 8) {
        s1_pidbuf[8 + rn] = (char)('0' + pid % 10);
        pid /= 10;
        rn++;
    }
    for (i = rn - 1; i >= 0; i--)
        s1_pidbuf[n++] = s1_pidbuf[8 + i];
#else
    /* Guest pid is 1..255: at most three decimal digits. */
    unsigned char p = (unsigned char)pid;
    unsigned char d = 0;
    if (p == 0)
        p = 1;
    if (p >= 200) {
        s1_pidbuf[n++] = '2';
        p = (unsigned char)(p - 200);
    } else if (p >= 100) {
        s1_pidbuf[n++] = '1';
        p = (unsigned char)(p - 100);
    }
    if (p >= 80) {
        d += 8;
        p = (unsigned char)(p - 80);
    }
    if (p >= 40) {
        d += 4;
        p = (unsigned char)(p - 40);
    }
    if (p >= 20) {
        d += 2;
        p = (unsigned char)(p - 20);
    }
    if (p >= 10) {
        d += 1;
        p = (unsigned char)(p - 10);
    }
    if (n != 0 || d != 0)
        s1_pidbuf[n++] = (char)('0' + d);
    s1_pidbuf[n++] = (char)('0' + p);
#endif
    s1_pidbuf[n++] = '\n';
    return write(fd, s1_pidbuf, (size_t)n) == n ? 0 : -1;
}

#ifdef WPU_S1_HOST_TEST
static const char *s1_reclaim_path(char *buf, size_t cap)
{
    static const char suffix[] = ".rlk";
    size_t n = strlen(S1_LEASE_PATH);
    if (n + sizeof suffix > cap)
        return NULL;
    memcpy(buf, S1_LEASE_PATH, n);
    memcpy(buf + n, suffix, sizeof suffix);
    return buf;
}
#else
#define S1_RECLAIM_PATH (S1_LEASE_PATH ".rlk")
#endif

/* Existing owner pid conflict: unreadable (-1) or a live other pid is
 * CONTENTION; 0/empty, self (pid reuse) and dead pids are recoverable. */
static int s1_pid_conflict(int pid, int self)
{
    if (pid < 0)
        return 1;
    return pid > 0 && pid != self && S1_PID_LIVE(pid);
}

/* Reclaim lock <lease>.rlk: records its own owner pid and is held across
 * lease open/create, pid write and path readback for every acquire.  An
 * existing lock whose pid is live, unreadable OR EMPTY is CONTENTION
 * (A2-3724 LEASE-07: an empty .rlk may be a live creator between O_EXCL
 * create and pid write, so breaking it can admit a second owner; degrade
 * to software instead); only an orphaned dead or stale-self lock is broken. */
static int s1_lock_acquire(const char *rpath, int self)
{
    int round;
    for (round = 0; round < 4; round++) {
        int rfd = open(rpath, O_RDWR | O_CREAT | O_EXCL, 0644);
        if (rfd >= 0) {
            if (s1_lease_write_pid(rfd, self) != 0 ||
                s1_lease_read_pid_at(rpath) != self) {
                close(rfd);
                return -1;    /* path replaced under us: software route */
            }
            return rfd;
        }
        if (errno != EEXIST)
            return -1;
        {
            int existing = s1_lease_read_pid_at(rpath);
            if (existing == 0 || s1_pid_conflict(existing, self))
                return 0;     /* empty/live/unreadable lock: CONTENTION (LEASE-07) */
        }
        (void)unlink(rpath);  /* orphaned dead/self lock: break */
    }
    return 0;
}

/* Close then unlink only if the path still records us: an orphan-lock
 * breaker with a stale read must not make us unlink its new lock.  Returns
 * true when we owned the lock and removed it. */
static int s1_lock_release(int rfd, const char *rpath, int self)
{
    int owned;
    close(rfd);
    owned = s1_lease_read_pid_at(rpath) == self;
    if (owned)
        (void)unlink(rpath);
    return owned;
}

/* Close a lease fd and unlink the path only if it still records us. */
static void s1_lease_cleanup(int fd, int self)
{
    close(fd);
    if (s1_lease_read_pid_at(S1_LEASE_PATH) == self)
        (void)unlink(S1_LEASE_PATH);
}

static int s1_lease_acquire(int *fd_out)
{
    int self = s1_self_pid();
#ifdef WPU_S1_HOST_TEST
    /* Host tests may use a lease path under a deep TMPDIR (CI runs under
     * build/trunk-ci/tmp.*); the reclaim-lock suffix must never truncate the
     * path into a silent software fallback. */
    char rbuf[PATH_MAX];
    const char *rpath = s1_reclaim_path(rbuf, sizeof rbuf);
#else
    const char *rpath = S1_RECLAIM_PATH;
#endif
    int lfd, fd, reclaimed = 0;
    if (!rpath)
        return -1;
    lfd = s1_lock_acquire(rpath, self);
    if (lfd <= 0)
        return lfd;            /* -1 error, 0 lock busy: CONTENTION */
    fd = open(S1_LEASE_PATH, O_RDWR | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        if (errno != EEXIST) {
            (void)s1_lock_release(lfd, rpath, self);
            return -1;
        }
        if (s1_pid_conflict(s1_lease_read_pid_at(S1_LEASE_PATH), self)) {
            (void)s1_lock_release(lfd, rpath, self);
            return 0;          /* unreadable/live owner: CONTENTION */
        }
        /* Stale lease: empty (owner killed between create and pid
         * write), dead owner, or stale self pid (the in-process gate
         * proves this process does not own it; Wozix pids are reused
         * slots).  We hold the reclaim lock across unlink + recreate. */
        S1_TEST_PHASE(WPU_S1_HOOK_AFTER_LEASE_READ);
        (void)unlink(S1_LEASE_PATH);
        fd = open(S1_LEASE_PATH, O_RDWR | O_CREAT | O_EXCL, 0644);
        if (fd < 0) {
            int err = errno;
            (void)s1_lock_release(lfd, rpath, self);
            return err == EEXIST ? 0 : -1;
        }
        reclaimed = 1;
    }
    S1_TEST_PHASE(WPU_S1_HOOK_AFTER_LEASE_CREATE);
    if (s1_lease_write_pid(fd, self) != 0 ||
        s1_lease_read_pid_at(S1_LEASE_PATH) != self) {
        s1_lease_cleanup(fd, self);
        (void)s1_lock_release(lfd, rpath, self);
        return -1;
    }
    /* Final lock-ownership verification and safe release: an orphan-lock
     * breaker must not let us return a lease without still holding the
     * reclaim lock, nor make us unlink another owner's lock on failure. */
    if (!s1_lock_release(lfd, rpath, self)) {
        s1_lease_cleanup(fd, self);
        return -1;
    }
    *fd_out = fd;
    return reclaimed ? 2 : 1;
}

/* The one release helper: close first, then unlink (RFC section 3). */
static void s1_lease_release(int fd)
{
    if (fd < 0)
        return;
    close(fd);
    (void)unlink(S1_LEASE_PATH);
}

/* --- probe --- */
int wpu_s1_stream_probe(void)
{
    if (!maux_offload_enabled())
        return 0;
    if (s1_rd(WPU_S1_REG_ID0) != (uint8_t)'W')
        return 0;
    if (s1_rd(WPU_S1_REG_ID1) != (uint8_t)'P')
        return 0;
    if (s1_rd(WPU_S1_REG_SLOT) != 1u)
        return 0;
    return (s1_rd(WPU_S1_REG_CAPS) & WPU_S1_CAP_STREAM) != 0;
}

/* --- bounded STATUS poll (RFC section 5) --- */
static unsigned s1_modeled_polls(unsigned op, unsigned len)
{
    if (op >= WPU_S1_OP_CRC32_INIT)
        return 27u;
    return 21u + len / 64u;      /* 21 @<=1024 B rising to ~85 @4096 B */
}

/* A2-3796 (A2-3763 Rank 1): FIFO staging was the largest removable guest
 * cost in the Slot-1 stream path (41.5 cyc/B in the generic 16-bit pointer
 * loop).  Stage 256-byte pages with `lda (zp),y / sta $C096 / iny / bne`
 * (14 cyc/B); the page-aligned base keeps the indexed load inside one page
 * (no page-crossing penalty) and Y wraps 0->255 without touching the
 * pointer.  A counted (zp),y loop handles the <256-byte tail.  The host
 * test and cc65 builds keep the portable loop below (the asm writes
 * $C096 and the host test drives a fake register window). */
#if defined(__clang__) && !defined(WPU_S1_HOST_TEST)
static void s1_fifo_page(const uint8_t *page, uint8_t y0)
{
    __asm__ volatile(
        "ldy %1\n"
        "1:\n"
        "lda (%0),y\n"
        "sta $C096\n"
        "iny\n"
        "bne 1b\n"
        : : "r"(page), "r"(y0) : "a", "y", "memory");
}

static void s1_fifo_counted(const uint8_t *page, uint8_t y0, uint8_t yend)
{
    __asm__ volatile(
        "ldy %1\n"
        "1:\n"
        "lda (%0),y\n"
        "sta $C096\n"
        "iny\n"
        "cpy %2\n"
        "bne 1b\n"
        : : "r"(page), "r"(y0), "r"(yend) : "a", "y", "memory");
}
#endif

static void s1_fifo_fill(const uint8_t *buf, unsigned len)
{
#if defined(__clang__) && !defined(WPU_S1_HOST_TEST)
    while (len != 0) {
        unsigned low = (unsigned)(uintptr_t)buf & 0xFFu;
        unsigned to_end = 256u - low;
        const uint8_t *page = (const uint8_t *)((uintptr_t)buf - low);
        if (len >= to_end) {
            /* Pushes 256 - low bytes through the page end (low == 0 is a
             * full page); Y wraps to 0 and the bne exits. */
            s1_fifo_page(page, (uint8_t)low);
            buf += to_end;
            len -= to_end;
        } else {
            /* Tail shorter than the page remainder: stop Y at low + len. */
            s1_fifo_counted(page, (uint8_t)low, (uint8_t)(low + len));
            return;
        }
    }
#else
    unsigned i;
    for (i = 0; i < len; i++)
        s1_wr(WPU_S1_REG_FIFO, buf[i]);
#endif
}

/* Feed buf[0..len) as one staged op and START it; poll bounded.
 * Returns 0 DONE, -1 timeout, -2 ERR (incl. ERR_NO_STREAM). */
static int s1_exec(uint8_t op, const uint8_t *buf, unsigned len)
{
    unsigned budget, spins = 0;
    uint8_t st;
    s1_fifo_fill(buf, len);
    s1_wr(WPU_S1_REG_OP, op);
    s1_wr(WPU_S1_REG_LENLO, (uint8_t)len);
    s1_wr(WPU_S1_REG_LENHI, (uint8_t)(len >> 8));
    s1_wr(WPU_S1_REG_CTRL, WPU_S1_CTRL_START);
    budget = 4u * s1_modeled_polls(op, len);
    if (budget < 512u)
        budget = 512u;
    for (;;) {
        st = s1_rd(WPU_S1_REG_STATUS);
        if ((st & WPU_S1_STATUS_DONE) != 0)
            return 0;
        if ((st & WPU_S1_STATUS_ERR) != 0)
            return -2;
        if (++spins >= budget)
            return -1;
    }
}

static unsigned s1_out_len(void)
{
    return (unsigned)s1_rd(WPU_S1_REG_OUTLEN) |
           ((unsigned)s1_rd(WPU_S1_REG_OUTLEN + 1u) << 8);
}

/* Hardware failure teardown: RESET (always accepted), release lease. */
static void s1_hw_fail(int *lease_fd)
{
    s1_wr(WPU_S1_REG_CTRL, WPU_S1_CTRL_RESET);
    s1_lease_release(*lease_fd);
    *lease_fd = -1;
}

/* In-process stream gate (inner lock; the fd-held lease is the
 * cross-process lock).  A2-3984: shared through offload.c's tiny
 * wpu_plane_gate_* pair so a legacy stream and a dynamic runtime
 * context exclude each other in one process too (RFC #125 s3.7);
 * no MMIO one-shot paths are pulled in. */
static wpu_offload_status_t s1_gate_begin(void)
{
    return wpu_plane_gate_try() ? WPU_OFFLOAD_OK : WPU_OFFLOAD_CONTENTION;
}
static void s1_gate_end(void) { wpu_plane_gate_release(); }

/* Shared device bring-up for a stream init op: probe + lease + gate.
 * Returns 1 device ready (*reclaimed set when a dead lease was broken),
 * 0 software route (*why = SW/CONTENTION). */
static int s1_stream_open(int *lease_fd, int *reclaimed,
                          wpu_offload_status_t *why)
{
    int acq;
    *lease_fd = -1;
    *reclaimed = 0;
    if (!wpu_s1_stream_probe()) {
        *why = WPU_OFFLOAD_SW;
        return 0;
    }
    if (s1_gate_begin() != WPU_OFFLOAD_OK) {
        *why = WPU_OFFLOAD_CONTENTION;   /* in-process gate (inner) */
        return 0;
    }
    acq = s1_lease_acquire(lease_fd);
    if (acq <= 0) {
        s1_gate_end();
        *why = acq == 0 ? WPU_OFFLOAD_CONTENTION : WPU_OFFLOAD_SW;
        return 0;
    }
    if (acq == 2) {
        *reclaimed = 1;                  /* RESET before first START */
        s1_wr(WPU_S1_REG_CTRL, WPU_S1_CTRL_RESET);
    }
    *why = WPU_OFFLOAD_OK;
    return 1;
}

static void s1_stream_close(int *lease_fd)
{
    s1_lease_release(*lease_fd);
    *lease_fd = -1;
    s1_gate_end();
}

/* --- SHA-256 --- */
wpu_offload_status_t wpu_s1_sha256_init(wpu_s1_sha256_ctx *ctx)
{
    wpu_offload_status_t why = WPU_OFFLOAD_SW;
    int reclaimed = 0;
    memset(ctx, 0, sizeof *ctx);
    ctx->lease_fd = -1;
    if (!s1_stream_open(&ctx->lease_fd, &reclaimed, &why))
        return why;                      /* SW route, sw ctx ready */
    ctx->owner_pid = s1_self_pid();
    if (s1_exec(WPU_S1_OP_SHA256_INIT, (const uint8_t *)"", 0) != 0) {
        s1_hw_fail(&ctx->lease_fd);
        s1_gate_end();
        return WPU_OFFLOAD_SW;
    }
    ctx->on_device = 1;
    ctx->route = WPU_S1_ROUTE_SLOT1;
    return WPU_OFFLOAD_OK;
}

int wpu_s1_sha256_update(wpu_s1_sha256_ctx *ctx, const uint8_t *buf,
                         size_t len)
{
    if (ctx->failed)
        return -1;
    if (s1_ctx_foreign(ctx->owner_pid)) {
        ctx->on_device = 0;      /* forked child: never touch hw/lease */
        ctx->failed = 1;
        ctx->route = WPU_S1_ROUTE_SW;
        return -1;
    }
    if (!ctx->on_device)
        return -1;               /* caller runs its software core */
    while (len > 0) {
        unsigned n = len > WPU_S1_STAGE_MAX ? WPU_S1_STAGE_MAX : (unsigned)len;
        if (s1_exec(WPU_S1_OP_SHA256_UPDATE, buf, n) != 0) {
            s1_hw_fail(&ctx->lease_fd);
            s1_gate_end();
            ctx->on_device = 0;
            ctx->failed = 1;
            ctx->route = WPU_S1_ROUTE_SW;
            return -1;
        }
        buf += n;
        len -= n;
    }
    return 0;
}

int wpu_s1_sha256_finish(wpu_s1_sha256_ctx *ctx, uint8_t md[32])
{
    unsigned i;
    if (ctx->failed)
        return -1;
    if (s1_ctx_foreign(ctx->owner_pid)) {
        ctx->on_device = 0;      /* forked child: never touch hw/lease */
        ctx->failed = 1;
        ctx->route = WPU_S1_ROUTE_SW;
        return -1;
    }
    if (!ctx->on_device)
        return -1;               /* caller runs its software core */
    if (s1_exec(WPU_S1_OP_SHA256_FINAL, (const uint8_t *)"", 0) != 0 ||
        s1_out_len() != 32u) {
        s1_hw_fail(&ctx->lease_fd);
        s1_gate_end();
        ctx->on_device = 0;
        ctx->failed = 1;
        ctx->route = WPU_S1_ROUTE_SW;
        return -1;
    }
    for (i = 0; i < 32u; i++)
        md[i] = s1_rd(WPU_S1_REG_FIFO);
    ctx->on_device = 0;
    s1_stream_close(&ctx->lease_fd);
    return 0;
}

void wpu_s1_sha256_abort(wpu_s1_sha256_ctx *ctx)
{
    if (s1_ctx_foreign(ctx->owner_pid))
        return;                  /* forked child: parent owns the lease */
    if (ctx->on_device) {
        s1_wr(WPU_S1_REG_CTRL, WPU_S1_CTRL_RESET);
        ctx->on_device = 0;
    }
    if (ctx->lease_fd >= 0)
        s1_stream_close(&ctx->lease_fd);
}

/* --- CRC-32 (IEEE) --- */
wpu_offload_status_t wpu_s1_crc32_init(wpu_s1_crc32_ctx *ctx)
{
    wpu_offload_status_t why = WPU_OFFLOAD_SW;
    int reclaimed = 0;
    memset(ctx, 0, sizeof *ctx);
    ctx->lease_fd = -1;
    if (!s1_stream_open(&ctx->lease_fd, &reclaimed, &why))
        return why;
    ctx->owner_pid = s1_self_pid();
    if (s1_exec(WPU_S1_OP_CRC32_INIT, (const uint8_t *)"", 0) != 0) {
        s1_hw_fail(&ctx->lease_fd);
        s1_gate_end();
        return WPU_OFFLOAD_SW;
    }
    ctx->on_device = 1;
    ctx->route = WPU_S1_ROUTE_SLOT1;
    return WPU_OFFLOAD_OK;
}

int wpu_s1_crc32_update(wpu_s1_crc32_ctx *ctx, const uint8_t *buf,
                        size_t len)
{
    if (ctx->failed)
        return -1;
    if (s1_ctx_foreign(ctx->owner_pid)) {
        ctx->on_device = 0;      /* forked child: never touch hw/lease */
        ctx->failed = 1;
        ctx->route = WPU_S1_ROUTE_SW;
        return -1;
    }
    if (!ctx->on_device)
        return -1;               /* caller runs its software core */
    while (len > 0) {
        unsigned n = len > WPU_S1_STAGE_MAX ? WPU_S1_STAGE_MAX : (unsigned)len;
        if (s1_exec(WPU_S1_OP_CRC32_UPDATE, buf, n) != 0) {
            s1_hw_fail(&ctx->lease_fd);
            s1_gate_end();
            ctx->on_device = 0;
            ctx->failed = 1;
            ctx->route = WPU_S1_ROUTE_SW;
            return -1;
        }
        buf += n;
        len -= n;
    }
    return 0;
}

int wpu_s1_crc32_finish(wpu_s1_crc32_ctx *ctx, uint32_t *out)
{
    unsigned i;
    uint32_t v = 0;
    if (ctx->failed)
        return -1;
    if (s1_ctx_foreign(ctx->owner_pid)) {
        ctx->on_device = 0;      /* forked child: never touch hw/lease */
        ctx->failed = 1;
        ctx->route = WPU_S1_ROUTE_SW;
        return -1;
    }
    if (!ctx->on_device)
        return -1;               /* caller runs its software core */
    if (s1_exec(WPU_S1_OP_CRC32_FINAL, (const uint8_t *)"", 0) != 0 ||
        s1_out_len() != 4u) {
        s1_hw_fail(&ctx->lease_fd);
        s1_gate_end();
        ctx->on_device = 0;
        ctx->failed = 1;
        ctx->route = WPU_S1_ROUTE_SW;
        return -1;
    }
    for (i = 0; i < 4u; i++)
        v |= (uint32_t)s1_rd(WPU_S1_REG_FIFO) << (8u * i);
    *out = v;
    ctx->on_device = 0;
    s1_stream_close(&ctx->lease_fd);
    return 0;
}

void wpu_s1_crc32_abort(wpu_s1_crc32_ctx *ctx)
{
    if (s1_ctx_foreign(ctx->owner_pid))
        return;                  /* forked child: parent owns the lease */
    if (ctx->on_device) {
        s1_wr(WPU_S1_REG_CTRL, WPU_S1_CTRL_RESET);
        ctx->on_device = 0;
    }
    if (ctx->lease_fd >= 0)
        s1_stream_close(&ctx->lease_fd);
}

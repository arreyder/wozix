/* A2-3696: Slot-1 WPU streaming + fd-held lease. See wpu_slot1_stream.h
 * and docs/architecture/slot1-wpu-streaming-ownership.md (A2-3687 RFC).
 * 0 kernel bytes: open(O_EXCL)/read/write/close/unlink/kill/getpid,
 * SYS_KSTAT op-2 liveness, and the firmware CTRL.RESET semantics. */
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include <signal.h>
#ifndef WPU_S1_HOST_TEST
#include <kstat.h>
#endif

#include <wpu_slot1_stream.h>

#ifndef WPU_S1_HOST_TEST
static uint8_t *s1_base = (uint8_t *)0xC090u;   /* slot-1 DEVSEL window */
static uint8_t s1_rd(unsigned reg) { return s1_base[reg]; }
static void s1_wr(unsigned reg, uint8_t v) { s1_base[reg] = v; }
#else
static uint8_t s1_rd(unsigned reg) { return wpu_s1s_reg_read(reg); }
static void s1_wr(unsigned reg, uint8_t v) { wpu_s1s_reg_write(reg, v); }
#endif

void wpu_s1_stream_set_base(void *base)
{
#ifndef WPU_S1_HOST_TEST
    s1_base = (uint8_t *)base;
#else
    (void)base; /* host tests back the window through the reg hooks */
#endif
}

static const char *s1_lease_path = "/var/run/wpu-stream.lck";
void wpu_s1_stream_set_lease_path(const char *path) { s1_lease_path = path; }

int wpu_s1_stream_trace(void)
{
    const char *v = getenv("WOZIX_OFFLOAD_TRACE");
    return v && v[0] == '1' && v[1] == '\0';
}

/* --- liveness: SYS_KSTAT op-2 mask (permission-free), kill fallback --- */
static int s1_pid_live_default(int pid)
{
    if (pid <= 0 || pid > 255)
        return 0;
#ifndef WPU_S1_HOST_TEST
    {
        struct maux_kstat_mask mask;
        if (maux_kstat_mask(&mask) == 0 && maux_kstat_live(&mask, pid))
            return 1;
    }
#endif
    return kill((pid_t)pid, 0) == 0;
}
static wpu_s1_pid_live_fn s1_pid_live = s1_pid_live_default;
void wpu_s1_stream_set_pid_live(wpu_s1_pid_live_fn fn)
{
    s1_pid_live = fn ? fn : s1_pid_live_default;
}

static int s1_self_pid(void) { return (int)getpid(); }

/* --- fd-held lease (RFC section 3) --- */
/* Acquire outcomes: 1 = acquired fresh, 2 = acquired by reclaiming a
 * dead owner's lease (caller must CTRL.RESET before first START),
 * 0 = live contention, -1 = other failure (treat as contention). */
static int s1_lease_read_pid(int *pid)
{
    char buf[16];
    int fd = open(s1_lease_path, O_RDONLY);
    ssize_t n;
    int v = 0, seen = 0;
    if (fd < 0)
        return -1;
    n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return -1;
    buf[n] = '\0';
    {
        int i;
        for (i = 0; buf[i] >= '0' && buf[i] <= '9'; i++) {
            v = v * 10 + (buf[i] - '0');
            seen = 1;
        }
    }
    if (!seen)
        return -1;
    *pid = v;
    return 0;
}

static void s1_lease_write_pid(int fd)
{
    char buf[16];
    int pid = s1_self_pid(), n = 0, i;
    char rev[8];
    int rn = 0;
    if (pid <= 0)
        pid = 1;
    while (pid > 0 && rn < (int)sizeof rev) {
        rev[rn++] = (char)('0' + pid % 10);
        pid /= 10;
    }
    for (i = rn - 1; i >= 0; i--)
        buf[n++] = rev[i];
    buf[n++] = '\n';
    (void)!write(fd, buf, (size_t)n);
}

static int s1_lease_acquire(int *fd_out)
{
    int round;
    for (round = 0; round < 4; round++) {
        int fd = open(s1_lease_path, O_RDWR | O_CREAT | O_EXCL, 0644);
        int pid = 0, tries;
        if (fd >= 0) {
            s1_lease_write_pid(fd);
            *fd_out = fd;
            return round == 0 ? 1 : 2;
        }
        /* Exists (or a non-EEXIST open failure): read the owner pid.
         * Racer mid-create: empty file reads fail; retry the read. */
        for (tries = 0; tries < 3 && s1_lease_read_pid(&pid) != 0; tries++)
            ;
        if (pid <= 0)
            continue;            /* vanished or mid-create: retry */
        if (s1_pid_live(pid))
            return 0;            /* live owner: CONTENTION */
        (void)unlink(s1_lease_path);   /* dead: reclaim + retry */
    }
    return 0;
}

/* The one release helper: close first, then unlink (RFC section 3). */
static void s1_lease_release(int fd)
{
    if (fd < 0)
        return;
    close(fd);
    (void)unlink(s1_lease_path);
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

/* Feed buf[0..len) as one staged op and START it; poll bounded.
 * Returns 0 DONE, -1 timeout, -2 ERR (incl. ERR_NO_STREAM). */
static int s1_exec(uint8_t op, const uint8_t *buf, unsigned len)
{
    unsigned budget, spins = 0, i;
    uint8_t st;
    for (i = 0; i < len; i++)
        s1_wr(WPU_S1_REG_FIFO, buf[i]);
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
 * cross-process lock).  Deliberately local to this module: pulling
 * wpu_offload.o for its gate would drag the MMIO_V1 one-shot paths
 * into size-tight tools such as sha256sum (A2-3696). */
static int s1_gate_open;
static wpu_offload_status_t s1_gate_begin(void)
{
    if (s1_gate_open)
        return WPU_OFFLOAD_CONTENTION;
    s1_gate_open = 1;
    return WPU_OFFLOAD_OK;
}
static void s1_gate_end(void) { s1_gate_open = 0; }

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
    if (ctx->on_device) {
        s1_wr(WPU_S1_REG_CTRL, WPU_S1_CTRL_RESET);
        ctx->on_device = 0;
    }
    if (ctx->lease_fd >= 0)
        s1_stream_close(&ctx->lease_fd);
}


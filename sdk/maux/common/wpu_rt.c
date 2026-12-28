/* A2-3984: Wozix SDK Slot-1 dynamic WPU runtime client (RFC #125 v1.0).
 * See sdk/maux/include/wpu_rt.h and
 * docs/architecture/wpu-dynamic-runtime-abi.md section 3.8.
 * Userland-only: 0 kernel bytes, 0 firmware changes. */
#ifdef WPU_RT_HOST_TEST
#define _POSIX_C_SOURCE 200809L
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
#ifndef WPU_RT_HOST_TEST
#include <kstat.h>
#include "internal.h"
#endif

#include <wpu.h>
#include <wpu_rt.h>
#include "wpu_gate.h"

/* ------------------------------------------------------------------ */
/* Register access: volatile $C090-$C09F on guest, host hook in tests. */
#ifndef WPU_RT_HOST_TEST
#define RT_REG(reg) (*(volatile uint8_t *)(0xC090u + (reg)))
static uint8_t rt_rd(unsigned reg) { return RT_REG(reg); }
static void rt_wr(unsigned reg, uint8_t v) { RT_REG(reg) = v; }
#else
static uint8_t rt_rd(unsigned reg) { return wpu_rts_reg_read(reg); }
static void rt_wr(unsigned reg, uint8_t v) { wpu_rts_reg_write(reg, v); }
#endif

static uint16_t rt_rd16(unsigned reg)
{
    return (uint16_t)((uint16_t)rt_rd(reg) |
                      (uint16_t)((uint32_t)rt_rd(reg + 1u) << 8));
}

static uint32_t rt_rd32(unsigned reg)
{
    return (uint32_t)rt_rd(reg) |
           ((uint32_t)rt_rd(reg + 1u) << 8) |
           ((uint32_t)rt_rd(reg + 2u) << 16) |
           ((uint32_t)rt_rd(reg + 3u) << 24);
}

static uint32_t rt_get32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t rt_get16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint32_t)p[1] << 8));
}

static void rt_put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void rt_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* ------------------------------------------------------------------ */
/* Lease + liveness (same /var/run/wpu-stream.lck ownership contract as
 * wpu_slot1_stream.c: A2-3696/A2-3706/A2-3724/A2-3755, RFC s3.7). */
#ifdef WPU_RT_HOST_TEST
static const char *rt_lease_path = "/var/run/wpu-stream.lck";
void wpu_rt_set_lease_path(const char *path)
{
    rt_lease_path = path ? path : "/var/run/wpu-stream.lck";
}
#define RT_LEASE_PATH (rt_lease_path)
#else
#define RT_LEASE_PATH "/var/run/wpu-stream.lck"
#endif

static int rt_self_pid(void) { return (int)getpid(); }

static int rt_pid_live_default(int pid)
{
#ifdef WPU_RT_HOST_TEST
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

#ifdef WPU_RT_HOST_TEST
static wpu_rt_pid_live_fn rt_pid_live = rt_pid_live_default;
void wpu_rt_set_pid_live(wpu_rt_pid_live_fn fn)
{
    rt_pid_live = fn ? fn : rt_pid_live_default;
}
#define RT_PID_LIVE(pid) (rt_pid_live(pid))
#else
#define RT_PID_LIVE(pid) rt_pid_live_default(pid)
#endif

#ifdef WPU_RT_HOST_TEST
static char rt_pidbuf[16];
#else
static char rt_pidbuf[8];
static int rt_pidfd, rt_pidn;
#endif

/* Read owner pid from path: >0 pid, 0 empty, -1 open/read/format fail.
 * Unreadable/empty existing leases are CONTENTION except empty lease
 * recovery in rt_lease_acquire (same as wpu_slot1_stream.c). */
static int rt_lease_read_pid_at(const char *path)
{
#ifdef WPU_RT_HOST_TEST
    int fd = open(path, O_RDONLY);
    ssize_t n;
    int v = 0, i;
    if (fd < 0)
        return -1;
    n = read(fd, rt_pidbuf, sizeof rt_pidbuf - 1);
    close(fd);
    if (n < 0)
        return -1;
    if (n == 0)
        return 0;
    rt_pidbuf[n] = '\0';
    for (i = 0; rt_pidbuf[i] >= '0' && rt_pidbuf[i] <= '9'; i++) {
        if (v > (2147483647 - (rt_pidbuf[i] - '0')) / 10)
            return -1;
        v = v * 10 + (rt_pidbuf[i] - '0');
    }
    if (i == 0 || v == 0)
        return -1;
    return v;
#else
    int i;
    unsigned char v = 0;
    rt_pidfd = open(path, O_RDONLY);
    if (rt_pidfd < 0)
        return -1;
    rt_pidn = (int)read(rt_pidfd, rt_pidbuf, sizeof rt_pidbuf - 1);
    close(rt_pidfd);
    if (rt_pidn < 0 || rt_pidn > 4)
        return -1;
    if (rt_pidn == 0)
        return 0;
    rt_pidbuf[rt_pidn] = '\0';
    for (i = 0; i < 3; i++) {
        unsigned char c = (unsigned char)rt_pidbuf[i];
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

static int rt_lease_write_pid(int fd, int pid)
{
    int n = 0;
#ifdef WPU_RT_HOST_TEST
    int i;
    int rn = 0;
    if (pid <= 0)
        pid = 1;
    while (pid > 0 && rn < 8) {
        rt_pidbuf[8 + rn] = (char)('0' + pid % 10);
        pid /= 10;
        rn++;
    }
    for (i = rn - 1; i >= 0; i--)
        rt_pidbuf[n++] = rt_pidbuf[8 + i];
#else
    unsigned char p = (unsigned char)pid;
    unsigned char d = 0;
    if (p == 0)
        p = 1;
    if (p >= 200) {
        rt_pidbuf[n++] = '2';
        p = (unsigned char)(p - 200);
    } else if (p >= 100) {
        rt_pidbuf[n++] = '1';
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
        rt_pidbuf[n++] = (char)('0' + d);
    rt_pidbuf[n++] = (char)('0' + p);
#endif
    rt_pidbuf[n++] = '\n';
    return write(fd, rt_pidbuf, (size_t)n) == n ? 0 : -1;
}

#ifdef WPU_RT_HOST_TEST
static const char *rt_reclaim_path(char *buf, size_t cap)
{
    static const char suffix[] = ".rlk";
    size_t n = strlen(RT_LEASE_PATH);
    if (n + sizeof suffix > cap)
        return NULL;
    memcpy(buf, RT_LEASE_PATH, n);
    memcpy(buf + n, suffix, sizeof suffix);
    return buf;
}
#else
#define RT_RECLAIM_PATH (RT_LEASE_PATH ".rlk")
#endif

static int rt_pid_conflict(int pid, int self)
{
    if (pid < 0)
        return 1;
    return pid > 0 && pid != self && RT_PID_LIVE(pid);
}

/* Reclaim lock <lease>.rlk: O_EXCL + pid write/readback. An existing
 * lock whose pid is live, unreadable or EMPTY is CONTENTION; only a dead
 * or stale-self lock is broken. */
static int rt_lock_acquire(const char *rpath, int self)
{
    int round;
    for (round = 0; round < 4; round++) {
        int rfd = open(rpath, O_RDWR | O_CREAT | O_EXCL, 0644);
        if (rfd >= 0) {
            if (rt_lease_write_pid(rfd, self) != 0 ||
                rt_lease_read_pid_at(rpath) != self) {
                close(rfd);
                return -1;
            }
            return rfd;
        }
        if (errno != EEXIST)
            return -1;
        {
            int existing = rt_lease_read_pid_at(rpath);
            if (existing == 0 || rt_pid_conflict(existing, self))
                return 0;
        }
        (void)unlink(rpath);
    }
    return 0;
}

static int rt_lock_release(int rfd, const char *rpath, int self)
{
    int owned;
    close(rfd);
    owned = rt_lease_read_pid_at(rpath) == self;
    if (owned)
        (void)unlink(rpath);
    return owned;
}

static void rt_lease_cleanup(int fd, int self)
{
    close(fd);
    if (rt_lease_read_pid_at(RT_LEASE_PATH) == self)
        (void)unlink(RT_LEASE_PATH);
}

/* Returns 1 acquired fresh, 2 acquired by reclaiming stale/empty/self,
 * 0 live contention, -1 error (SW). */
static int rt_lease_acquire(int *fd_out)
{
    int self = rt_self_pid();
#ifdef WPU_RT_HOST_TEST
    char rbuf[PATH_MAX];
    const char *rpath = rt_reclaim_path(rbuf, sizeof rbuf);
#else
    const char *rpath = RT_RECLAIM_PATH;
#endif
    int lfd, fd, reclaimed = 0;
    if (!rpath)
        return -1;
    lfd = rt_lock_acquire(rpath, self);
    if (lfd <= 0)
        return lfd;
    fd = open(RT_LEASE_PATH, O_RDWR | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        if (errno != EEXIST) {
            (void)rt_lock_release(lfd, rpath, self);
            return -1;
        }
        if (rt_pid_conflict(rt_lease_read_pid_at(RT_LEASE_PATH), self)) {
            (void)rt_lock_release(lfd, rpath, self);
            return 0;
        }
        (void)unlink(RT_LEASE_PATH);
        fd = open(RT_LEASE_PATH, O_RDWR | O_CREAT | O_EXCL, 0644);
        if (fd < 0) {
            int err = errno;
            (void)rt_lock_release(lfd, rpath, self);
            return err == EEXIST ? 0 : -1;
        }
        reclaimed = 1;
    }
    if (rt_lease_write_pid(fd, self) != 0 ||
        rt_lease_read_pid_at(RT_LEASE_PATH) != self) {
        rt_lease_cleanup(fd, self);
        (void)rt_lock_release(lfd, rpath, self);
        return -1;
    }
    if (!rt_lock_release(lfd, rpath, self)) {
        rt_lease_cleanup(fd, self);
        return -1;
    }
    *fd_out = fd;
    return reclaimed ? 2 : 1;
}

/* Close first, then unlink only if the path still records us. */
static void rt_lease_release(int *fd, int self)
{
    if (fd == NULL || *fd < 0)
        return;
    close(*fd);
    *fd = -1;
    if (rt_lease_read_pid_at(RT_LEASE_PATH) == self)
        (void)unlink(RT_LEASE_PATH);
}

/* ------------------------------------------------------------------ */
/* Trace reporting. */
int wpu_rt_trace(void)
{
    const char *v = getenv("WOZIX_OFFLOAD_TRACE");
    return v && v[0] == '1' && v[1] == '\0';
}

const char *wpu_rt_reason_string(const wpu_rt_ctx *ctx)
{
    uint8_t r = ctx ? ctx->reason : WPU_RT_REASON_NONE;
    switch (r) {
    case WPU_RT_REASON_NO_OFFLOAD: return "no-offload";
    case WPU_RT_REASON_NO_CARD: return "no-card";
    case WPU_RT_REASON_OLD_FIRMWARE: return "old-firmware";
    case WPU_RT_REASON_CONTENTION: return "contention";
    case WPU_RT_REASON_INFO_MISMATCH: return "info-mismatch";
    case WPU_RT_REASON_TIMEOUT: return "timeout";
    case WPU_RT_REASON_VERIFY_FAIL: return "verify-fail";
    case WPU_RT_REASON_FUEL: return "fuel";
    case WPU_RT_REASON_BOUNDS: return "bounds";
    case WPU_RT_REASON_TRAP: return "trap";
    case WPU_RT_REASON_CAP: return "cap";
    case WPU_RT_REASON_CANCELLED: return "cancelled";
    case WPU_RT_REASON_PROTOCOL: return "protocol";
    case WPU_RT_REASON_FORKED: return "forked";
    case WPU_RT_REASON_OUTPUT: return "output";
    case WPU_RT_REASON_MODULE_INVALID: return "module-invalid";
    case WPU_RT_REASON_LEASE_ERROR: return "lease-error";
    default: return "none";
    }
}

const char *wpu_rt_route_string(const wpu_rt_ctx *ctx)
{
    return (ctx && ctx->route == WPU_RT_ROUTE_SLOT1) ? "slot1-rt-vm"
                                                      : "sw";
}

static void rt_wr_str(const char *s)
{
    size_t n;
    if (!s)
        return;
    n = strlen(s);
    if (n > 0u)
        (void)write(2, s, (unsigned)n);
}

static void rt_wr_hex32(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    char b[8];
    unsigned i;
    for (i = 0; i < 8u; i++) {
        b[7u - i] = hex[(unsigned)((v >> (4u * i)) & 0xFu)];
    }
    (void)write(2, b, 8u);
}

void wpu_rt_trace_report(const char *tool, const wpu_rt_ctx *ctx)
{
    if (!wpu_rt_trace())
        return;
    rt_wr_str(tool ? tool : "wpu_rt");
    rt_wr_str(": backend=");
    rt_wr_str(wpu_rt_route_string(ctx));
    rt_wr_str(" abi=1.0");
    if (ctx != NULL) {
        rt_wr_str(" max_module=0x");
        rt_wr_hex32(ctx->caps.max_module_bytes);
        rt_wr_str(" max_arena=0x");
        rt_wr_hex32(ctx->caps.max_arena_bytes);
        rt_wr_str(" max_fuel=0x");
        rt_wr_hex32(ctx->caps.max_instruction_budget);
        rt_wr_str(" max_stack=0x");
        rt_wr_hex32(ctx->caps.max_stack_entries);
        rt_wr_str(" max_load=0x");
        rt_wr_hex32(ctx->caps.max_load_chunk_bytes);
        rt_wr_str(" max_stream=0x");
        rt_wr_hex32(ctx->caps.max_stream_chunk_bytes);
        rt_wr_str(" max_oneshot=0x");
        rt_wr_hex32(ctx->caps.max_exec_oneshot_bytes);
        rt_wr_str(" max_output=0x");
        rt_wr_hex32(ctx->caps.max_output_bytes);
        rt_wr_str(" max_modules=0x");
        rt_wr_hex32(ctx->caps.max_modules);
        rt_wr_str(" window=0x");
        rt_wr_hex32(ctx->caps.stream_window_bytes);
        rt_wr_str(" features=0x");
        rt_wr_hex32(ctx->caps.feature_flags);
        rt_wr_str(" stage=0x");
        rt_wr_hex32(ctx->caps.stage_bytes);
        rt_wr_str(" last_result=0x");
        rt_wr_hex32(ctx->last_result);
        rt_wr_str(" last_err=0x");
        rt_wr_hex32(ctx->last_rt_err);
    }
    rt_wr_str(" reason=");
    rt_wr_str(wpu_rt_reason_string(ctx));
    rt_wr_str("\n");
}

/* ------------------------------------------------------------------ */
/* Module mirror + validation. */
static void rt_mods_clear(wpu_rt_ctx *ctx)
{
    memset(ctx->mods, 0, sizeof(ctx->mods));
    ctx->evict_cursor = 0;
}

static int rt_mod_find(const wpu_rt_ctx *ctx, uint32_t module_id)
{
    unsigned i;
    for (i = 0; i < 3u; i++) {
        if (ctx->mods[i].used && ctx->mods[i].module_id == module_id)
            return (int)i;
    }
    return -1;
}

static void rt_mod_remove(wpu_rt_ctx *ctx, uint32_t module_id)
{
    int i = rt_mod_find(ctx, module_id);
    if (i >= 0)
        ctx->mods[i].used = 0;
}

static void rt_mod_add(wpu_rt_ctx *ctx, uint32_t id, uint32_t fuel,
                       uint32_t mem)
{
    int i = rt_mod_find(ctx, id);
    unsigned slots = (unsigned)ctx->caps.max_modules;
    if (slots == 0u || slots > 3u)
        slots = 3u;
    if (i < 0) {
        unsigned k;
        for (k = 0; k < slots; k++) {
            if (!ctx->mods[k].used) {
                i = (int)k;
                break;
            }
        }
        if (i < 0) {
            unsigned c = (unsigned)ctx->evict_cursor;
            if (c >= slots)
                c = 0u;
            i = (int)c;
            ctx->evict_cursor = (uint8_t)((c + 1u) % slots);
        }
    }
    ctx->mods[i].module_id = id;
    ctx->mods[i].fuel_budget = fuel;
    ctx->mods[i].mem_ceiling = mem;
    ctx->mods[i].used = 1;
}

/* Validate a complete module image against discovered limits before any
 * register write (RFC s3.1.3 guest fail-closed rules). */
static int rt_validate_image(const uint8_t *img, uint32_t len,
                             const wpu_rt_caps_t *c,
                             uint32_t *id_out, uint32_t *mem_out,
                             uint32_t *fuel_out)
{
    uint32_t id, code_len, mem, stack, fuel, caps, entry, imports, code_off;

    if (img == NULL || len < 48UL || len > c->max_module_bytes)
        return 0;
    if (rt_get32(img + 0) != 0x31555057UL) /* "WPU1" */
        return 0;
    if (rt_get16(img + 4) != 1u || rt_get16(img + 6) != 48u)
        return 0;
    if (rt_get32(img + 44) != 0UL) /* reserved must be zero */
        return 0;
    id = rt_get32(img + 8);
    code_len = rt_get32(img + 12);
    mem = rt_get32(img + 16);
    stack = rt_get32(img + 20);
    fuel = rt_get32(img + 24);
    caps = rt_get32(img + 28);
    entry = rt_get32(img + 32);
    imports = rt_get32(img + 40);
    if (code_len < 1UL || code_len > 4096UL)
        return 0;
    if (mem < 1UL || mem > c->max_arena_bytes)
        return 0;
    if (stack < 1UL || stack > c->max_stack_entries)
        return 0;
    if (fuel < 1UL || fuel > c->max_instruction_budget)
        return 0;
    if ((caps & ~0x7fUL) != 0UL)
        return 0;
    if (imports > 8UL)
        return 0;
    if (entry >= code_len)
        return 0;
    code_off = 48UL + imports * 8UL;
    if (code_off + code_len != len)
        return 0;
    if (id_out)
        *id_out = id;
    if (mem_out)
        *mem_out = mem;
    if (fuel_out)
        *fuel_out = fuel;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Status/error helpers. */
static int rt_owner_ok(wpu_rt_ctx *ctx)
{
    if (ctx == NULL)
        return 0;
    if (ctx->owner_pid > 0 && ctx->owner_pid != rt_self_pid()) {
        ctx->failed = 1;
        ctx->route = WPU_RT_ROUTE_SW;
        ctx->reason = WPU_RT_REASON_FORKED;
        return 0;
    }
    return 1;
}

static void rt_set_err_reason(wpu_rt_ctx *ctx, uint32_t code)
{
    switch (code) {
    case WPU_RT_ERR_VERIFY: ctx->reason = WPU_RT_REASON_VERIFY_FAIL; break;
    case WPU_RT_ERR_FUEL: ctx->reason = WPU_RT_REASON_FUEL; break;
    case WPU_RT_ERR_BOUNDS: ctx->reason = WPU_RT_REASON_BOUNDS; break;
    case WPU_RT_ERR_TRAP: ctx->reason = WPU_RT_REASON_TRAP; break;
    case WPU_RT_ERR_CAP: ctx->reason = WPU_RT_REASON_CAP; break;
    case WPU_RT_ERR_CANCELLED: ctx->reason = WPU_RT_REASON_CANCELLED; break;
    default: ctx->reason = WPU_RT_REASON_PROTOCOL; break;
    }
}

static int rt_device_error(wpu_rt_ctx *ctx, uint8_t st)
{
    uint32_t code = (uint32_t)(st & WPU_RT_STATUS_CODE_MASK);
    uint32_t detail = rt_rd32(WPU_RT_REG_RES0);
    ctx->last_rt_err = code;
    ctx->last_detail = detail;
    rt_set_err_reason(ctx, code);
    return WPU_OFFLOAD_ERROR;
}

static int rt_timeout_teardown(wpu_rt_ctx *ctx)
{
    int saved_errno = errno;
    rt_wr(WPU_RT_REG_CTRL, WPU_RT_CTRL_RESET);
    if (ctx->lease_fd >= 0) {
        rt_lease_release(&ctx->lease_fd, ctx->owner_pid);
        wpu_plane_gate_release();
    }
    ctx->on_device = 0;
    ctx->failed = 1;
    ctx->route = WPU_RT_ROUTE_SW;
    ctx->reason = WPU_RT_REASON_TIMEOUT;
    ctx->session_active = 0;
    ctx->session_max_out_len = 0;
    ctx->last_result = 0;
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    rt_mods_clear(ctx);
    errno = saved_errno;
    return WPU_OFFLOAD_TIMEOUT;
}

/* Poll STATUS up to budget own reads: 1 DONE, 2 ERR, 0 timeout. */
static int rt_poll_status(uint32_t budget, uint8_t *st_out)
{
    uint32_t spins;
    uint8_t st = 0;
    if (budget == 0UL)
        budget = 1UL;
    for (spins = 0; spins < budget; spins++) {
        st = rt_rd(WPU_RT_REG_STATUS);
        if ((st & WPU_RT_STATUS_DONE) != 0u) {
            *st_out = st;
            return 1;
        }
        if ((st & WPU_RT_STATUS_ERR) != 0u) {
            *st_out = st;
            return 2;
        }
    }
    *st_out = st;
    return 0;
}

static uint32_t rt_default_polls(uint32_t fuel_budget)
{
    uint32_t q = (fuel_budget + 63UL) / 64UL;
    q *= 4UL;
    if (q < WPU_RT_POLL_MIN)
        q = WPU_RT_POLL_MIN;
    return q;
}

/* Resolve an exec poll budget: 0 = deterministic default from header
 * fuel; explicit must be finite <= WPU_RT_POLL_LIMIT_MAX. Returns 1 valid. */
static int rt_exec_budget(const wpu_rt_ctx *ctx, uint32_t fuel,
                          uint32_t poll_budget, uint32_t *out)
{
    (void)ctx;
    if (poll_budget == 0UL) {
        *out = rt_default_polls(fuel);
        return 1;
    }
    if (poll_budget > WPU_RT_POLL_LIMIT_MAX)
        return 0;
    *out = poll_budget;
    return 1;
}

/* Stage payload (p1 + p2 contiguous in FIFO), OP, IN_LEN, CTRL.START,
 * then bounded STATUS poll. p2 is used by one-shot EXEC without copying
 * the input into a second buffer. */
static int rt_cmd_start(wpu_rt_ctx *ctx, uint8_t op,
                        const uint8_t *p1, uint32_t l1,
                        const uint8_t *p2, uint32_t l2,
                        uint32_t budget, uint8_t *st_out)
{
    uint32_t i, total;
    uint8_t st = 0;
    int r;

    if (!ctx->on_device)
        return WPU_OFFLOAD_SW;
    if (l1 > ctx->caps.stage_bytes || l2 > ctx->caps.stage_bytes - l1) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    total = l1 + l2;
    if (total > 0xFFFFUL) {
        ctx->last_rt_err = WPU_S1F_ERR_TOO_BIG;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    if ((l1 != 0UL && p1 == NULL) || (l2 != 0UL && p2 == NULL)) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    if ((rt_rd(WPU_RT_REG_STATUS) & WPU_RT_STATUS_BUSY) != 0u) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_STATE;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    for (i = 0; i < l1; i++)
        rt_wr(WPU_RT_REG_FIFO, p1[i]);
    for (i = 0; i < l2; i++)
        rt_wr(WPU_RT_REG_FIFO, p2[i]);
    rt_wr(WPU_RT_REG_OP, op);
    rt_wr(WPU_RT_REG_LENLO, (uint8_t)total);
    rt_wr(WPU_RT_REG_LENHI, (uint8_t)(total >> 8));
    rt_wr(WPU_RT_REG_CTRL, WPU_RT_CTRL_START);
    r = rt_poll_status(budget, &st);
    if (r == 1) {
        if (st_out)
            *st_out = st;
        return WPU_OFFLOAD_OK;
    }
    if (r == 2) {
        if (st_out)
            *st_out = st;
        return rt_device_error(ctx, st);
    }
    return rt_timeout_teardown(ctx);
}

static int rt_stage_cmd(wpu_rt_ctx *ctx, uint8_t op,
                        const uint8_t *payload, uint32_t len,
                        uint32_t budget, uint8_t *st_out)
{
    return rt_cmd_start(ctx, op, payload, len, NULL, 0UL, budget, st_out);
}

/* INFO query: OP=0x10 then IN_LEN=selector; updates only RESULT. */
static int rt_info_query(uint32_t sel, uint32_t *out)
{
    uint8_t st = rt_rd(WPU_RT_REG_STATUS);
    if ((st & WPU_RT_STATUS_BUSY) != 0u)
        return 0;
    rt_wr(WPU_RT_REG_OP, WPU_RT_OP_INFO);
    rt_wr(WPU_RT_REG_LENLO, (uint8_t)sel);
    rt_wr(WPU_RT_REG_LENHI, (uint8_t)(sel >> 8));
    *out = rt_rd32(WPU_RT_REG_RES0);
    return 1;
}

static int rt_caps_valid(const wpu_rt_caps_t *c)
{
    if (c->signature != WPU_RT_SIGNATURE)
        return 0;
    if ((c->abi_version & 0xFFFF0000UL) != 0UL)
        return 0;
    if (((c->abi_version >> 8) & 0xFFUL) != (uint32_t)WPU_RT_ABI_MAJOR)
        return 0;
    if (c->max_module_bytes < 49UL || c->max_module_bytes > 4208UL)
        return 0;
    if (c->max_arena_bytes < 1UL || c->max_arena_bytes > 65536UL)
        return 0;
    if (c->max_instruction_budget < 1UL ||
        c->max_instruction_budget > 1000000UL)
        return 0;
    if (c->max_stack_entries < 1UL || c->max_stack_entries > 256UL)
        return 0;
    if (c->max_load_chunk_bytes < 1UL || c->max_load_chunk_bytes > 4096UL)
        return 0;
    if (c->max_stream_chunk_bytes < 1UL ||
        c->max_stream_chunk_bytes > 4096UL)
        return 0;
    if (c->max_exec_oneshot_bytes > 4088UL)
        return 0;
    if (c->max_output_bytes > 4096UL)
        return 0;
    if (c->max_modules < 1UL || c->max_modules > 3UL)
        return 0;
    if (c->stream_window_bytes < 1UL || c->stream_window_bytes > 4096UL)
        return 0;
    if (c->stage_bytes < 8UL || c->stage_bytes > 4096UL)
        return 0;
    if (c->max_load_chunk_bytes > c->stage_bytes ||
        c->max_stream_chunk_bytes > c->stage_bytes)
        return 0;
    if (c->max_exec_oneshot_bytes + 8UL > c->stage_bytes)
        return 0;
    if (c->max_output_bytes > c->max_arena_bytes)
        return 0;
    if ((c->feature_flags & (WPU_RT_FEATURE_STREAM_EXEC |
                             WPU_RT_FEATURE_CANCEL)) !=
        (WPU_RT_FEATURE_STREAM_EXEC | WPU_RT_FEATURE_CANCEL))
        return 0;
    return 1;
}

static int rt_fetch_caps(wpu_rt_ctx *ctx)
{
    uint32_t v;

#define RT_FETCH(sel, field)                                                   \
    do {                                                                       \
        if (!rt_info_query((sel), &v))                                         \
            return 0;                                                          \
        ctx->caps.field = v;                                                   \
    } while (0)
    RT_FETCH(0, signature);
    RT_FETCH(1, abi_version);
    RT_FETCH(2, max_module_bytes);
    RT_FETCH(3, max_arena_bytes);
    RT_FETCH(4, max_instruction_budget);
    RT_FETCH(5, max_stack_entries);
    RT_FETCH(6, max_load_chunk_bytes);
    RT_FETCH(7, max_stream_chunk_bytes);
    RT_FETCH(8, max_exec_oneshot_bytes);
    RT_FETCH(9, max_output_bytes);
    RT_FETCH(10, max_modules);
    RT_FETCH(11, stream_window_bytes);
    RT_FETCH(12, feature_flags);
    RT_FETCH(13, stage_bytes);
#undef RT_FETCH
    return 1;
}

/* Read-only discovery reason; never writes registers or lease files. */
static int rt_probe_reason(void)
{
    if (!maux_offload_enabled())
        return WPU_RT_REASON_NO_OFFLOAD;
    if (rt_rd(WPU_RT_REG_ID0) != (uint8_t)'W' ||
        rt_rd(WPU_RT_REG_ID1) != (uint8_t)'P' ||
        rt_rd(WPU_RT_REG_SLOT) != 1u)
        return WPU_RT_REASON_NO_CARD;
    if ((rt_rd(WPU_RT_REG_CAPS) & WPU_RT_CAP_RUNTIME) == 0u)
        return WPU_RT_REASON_OLD_FIRMWARE;
    return WPU_RT_REASON_NONE;
}

int wpu_rt_probe(void)
{
    int saved_errno = errno;
    int ok = rt_probe_reason() == WPU_RT_REASON_NONE;

    errno = saved_errno;
    return ok;
}

int wpu_rt_open(wpu_rt_ctx *ctx)
{
    int saved_errno = errno;
    int reason, acq, ret = WPU_OFFLOAD_ERROR;

    if (ctx == NULL)
        goto out;
    memset(ctx, 0, sizeof(*ctx));
    ctx->lease_fd = -1;
    ctx->route = WPU_RT_ROUTE_SW;
    ctx->reason = WPU_RT_REASON_NONE;

    reason = rt_probe_reason();
    if (reason != WPU_RT_REASON_NONE) {
        ctx->reason = (uint8_t)reason;
        ctx->failed = 1;
        wpu_rt_trace_report("wpu_rt", ctx);
        ret = WPU_OFFLOAD_SW;
        goto out;
    }
    if (!wpu_plane_gate_try()) {
        ctx->reason = WPU_RT_REASON_CONTENTION;
        ctx->failed = 1;
        wpu_rt_trace_report("wpu_rt", ctx);
        ret = WPU_OFFLOAD_CONTENTION;
        goto out;
    }
    acq = rt_lease_acquire(&ctx->lease_fd);
    if (acq <= 0) {
        wpu_plane_gate_release();
        ctx->lease_fd = -1;
        ctx->failed = 1;
        ctx->route = WPU_RT_ROUTE_SW;
        if (acq == 0) {
            ctx->reason = WPU_RT_REASON_CONTENTION;
            wpu_rt_trace_report("wpu_rt", ctx);
            ret = WPU_OFFLOAD_CONTENTION;
            goto out;
        }
        ctx->reason = WPU_RT_REASON_LEASE_ERROR;
        wpu_rt_trace_report("wpu_rt", ctx);
        ret = WPU_OFFLOAD_SW;
        goto out;
    }
    ctx->owner_pid = rt_self_pid();
    /* RFC s3.7: always reset on acquisition (fresh or reclaimed) before
     * INFO or any other write; bumps reset generation/invalidates old
     * modules and output. */
    rt_wr(WPU_RT_REG_CTRL, WPU_RT_CTRL_RESET);

    if (!rt_fetch_caps(ctx) || !rt_caps_valid(&ctx->caps)) {
        rt_wr(WPU_RT_REG_CTRL, WPU_RT_CTRL_RESET);
        rt_lease_release(&ctx->lease_fd, ctx->owner_pid);
        wpu_plane_gate_release();
        ctx->on_device = 0;
        ctx->failed = 1;
        ctx->route = WPU_RT_ROUTE_SW;
        ctx->reason = WPU_RT_REASON_INFO_MISMATCH;
        ctx->last_rt_err = 0;
        ctx->last_detail = 0;
        rt_mods_clear(ctx);
        wpu_rt_trace_report("wpu_rt", ctx);
        ret = WPU_OFFLOAD_SW;
        goto out;
    }
    ctx->on_device = 1;
    ctx->failed = 0;
    ctx->route = WPU_RT_ROUTE_SLOT1;
    ctx->reason = WPU_RT_REASON_NONE;
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    ctx->last_result = 0;
    rt_mods_clear(ctx);
    wpu_rt_trace_report("wpu_rt", ctx);
    ret = WPU_OFFLOAD_OK;
out:
    errno = saved_errno;
    return ret;
}

void wpu_rt_close(wpu_rt_ctx *ctx)
{
    int saved_errno = errno;

    if (ctx == NULL)
        goto out;
    if (ctx->owner_pid > 0 && ctx->owner_pid != rt_self_pid())
        goto out;               /* forked child: owner-only */
    if (ctx->lease_fd >= 0) {
        rt_wr(WPU_RT_REG_CTRL, WPU_RT_CTRL_RESET);
        rt_lease_release(&ctx->lease_fd, ctx->owner_pid);
        wpu_plane_gate_release();
    }
    ctx->on_device = 0;
    ctx->failed = 0;
    ctx->route = WPU_RT_ROUTE_SW;
    ctx->session_active = 0;
    ctx->session_max_out_len = 0;
    ctx->last_result = 0;
    rt_mods_clear(ctx);
out:
    errno = saved_errno;
}

void wpu_rt_caps(const wpu_rt_ctx *ctx, wpu_rt_caps_t *out)
{
    if (out == NULL)
        return;
    if (ctx != NULL && ctx->on_device)
        *out = ctx->caps;
    else
        memset(out, 0, sizeof(*out));
}

/* ------------------------------------------------------------------ */
/* Module load / unload. */
int wpu_rt_load(wpu_rt_ctx *ctx, const uint8_t *image, size_t len)
{
    uint32_t id = 0, mem = 0, fuel = 0, total, off, chunk_max, n;
    uint8_t hdr6[6];
    uint8_t st = 0;
    int rc;

    if (ctx == NULL)
        return WPU_OFFLOAD_ERROR;
    if (!rt_owner_ok(ctx))
        return WPU_OFFLOAD_ERROR;
    if (!ctx->on_device)
        return WPU_OFFLOAD_SW;
    if (len > ctx->caps.max_module_bytes) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_MODULE_INVALID;
        return WPU_OFFLOAD_ERROR;
    }
    total = (uint32_t)len;
    if (!rt_validate_image(image, total, &ctx->caps, &id, &mem, &fuel)) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_MODULE_INVALID;
        return WPU_OFFLOAD_ERROR;
    }
    rt_put32(hdr6, id);
    rt_put16(hdr6 + 4, total);
    rc = rt_stage_cmd(ctx, WPU_RT_OP_LOAD_BEGIN, hdr6, 6u,
                      WPU_RT_POLL_MIN, &st);
    if (rc != WPU_OFFLOAD_OK)
        return rc;
    chunk_max = ctx->caps.max_load_chunk_bytes;
    if (chunk_max > ctx->caps.stage_bytes)
        chunk_max = ctx->caps.stage_bytes;
    off = 0UL;
    while (off < total) {
        n = total - off;
        if (n > chunk_max)
            n = chunk_max;
        rc = rt_stage_cmd(ctx, WPU_RT_OP_LOAD_CHUNK, image + off, n,
                          WPU_RT_POLL_MIN, &st);
        if (rc != WPU_OFFLOAD_OK)
            return rc;
        off += n;
    }
    rc = rt_stage_cmd(ctx, WPU_RT_OP_LOAD_END, NULL, 0u,
                      WPU_RT_POLL_MIN, &st);
    if (rc != WPU_OFFLOAD_OK)
        return rc;
    rt_mod_add(ctx, id, fuel, mem);
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    ctx->last_result = rt_rd32(WPU_RT_REG_RES0);
    ctx->reason = WPU_RT_REASON_NONE;
    return WPU_OFFLOAD_OK;
}

int wpu_rt_unload(wpu_rt_ctx *ctx, uint32_t module_id)
{
    uint8_t payload[4];
    uint8_t st = 0;
    int rc;

    if (ctx == NULL)
        return WPU_OFFLOAD_ERROR;
    if (!rt_owner_ok(ctx))
        return WPU_OFFLOAD_ERROR;
    if (!ctx->on_device)
        return WPU_OFFLOAD_SW;
    if (ctx->session_active) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_STATE;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    rt_put32(payload, module_id);
    rc = rt_stage_cmd(ctx, WPU_RT_OP_UNLOAD, payload, 4u,
                      WPU_RT_POLL_MIN, &st);
    if (rc != WPU_OFFLOAD_OK)
        return rc;
    rt_mod_remove(ctx, module_id);
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    ctx->last_result = 0;
    ctx->reason = WPU_RT_REASON_NONE;
    return WPU_OFFLOAD_OK;
}

/* ------------------------------------------------------------------ */
/* Output drain/validation. */
static int rt_check_and_drain(wpu_rt_ctx *ctx, uint32_t out_len,
                              uint32_t max_out, uint8_t *out,
                              size_t out_cap, size_t *out_len_out)
{
    uint32_t i;
    if (out_len > ctx->caps.max_output_bytes || out_len > max_out) {
        for (i = 0; i < out_len; i++)
            (void)rt_rd(WPU_RT_REG_FIFO);
        ctx->reason = WPU_RT_REASON_OUTPUT;
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        return WPU_OFFLOAD_ERROR;
    }
    if (out_len > 0UL && (out == NULL || out_cap < out_len)) {
        for (i = 0; i < out_len; i++)
            (void)rt_rd(WPU_RT_REG_FIFO);
        ctx->reason = WPU_RT_REASON_OUTPUT;
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        return WPU_OFFLOAD_ERROR;
    }
    for (i = 0; i < out_len; i++)
        out[i] = rt_rd(WPU_RT_REG_FIFO);
    if (out_len_out)
        *out_len_out = (size_t)out_len;
    return WPU_OFFLOAD_OK;
}

/* ------------------------------------------------------------------ */
/* One-shot exec. */
int wpu_rt_exec(wpu_rt_ctx *ctx, uint32_t module_id,
                const uint8_t *in, size_t in_len,
                uint8_t *out, size_t out_cap, size_t *out_len,
                uint32_t *result, uint32_t poll_budget)
{
    uint8_t hdr[8];
    uint8_t st = 0;
    uint32_t budget = 0, maxout, total_in, res, olen;
    int mi, rc;

    if (result)
        *result = 0;
    if (out_len)
        *out_len = 0;
    if (ctx == NULL)
        return WPU_OFFLOAD_ERROR;
    if (!rt_owner_ok(ctx))
        return WPU_OFFLOAD_ERROR;
    if (!ctx->on_device)
        return WPU_OFFLOAD_SW;
    mi = rt_mod_find(ctx, module_id);
    if (mi < 0) {
        ctx->last_rt_err = WPU_RT_ERR_NO_MODULE;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    /* One-shot API has no explicit max_out_len argument: out_cap is
     * the command header max_out_len (0 = scalar-only result with no
     * FIFO output), bounded by MAX_OUTPUT_BYTES and the module
     * mem_ceiling. Compare size_t values against uint32 limits without
     * narrowing the limits to 16-bit size_t. */
    if (in_len > ctx->caps.max_exec_oneshot_bytes ||
        (uint32_t)in_len > ctx->mods[mi].mem_ceiling ||
        (uint32_t)in_len + 8u > ctx->caps.stage_bytes) {
        ctx->last_rt_err = WPU_S1F_ERR_TOO_BIG;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    if (out_cap > ctx->caps.max_output_bytes ||
        (uint32_t)out_cap > ctx->mods[mi].mem_ceiling) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    total_in = (uint32_t)in_len;
    maxout = (uint32_t)out_cap;
    if (total_in != 0UL && in == NULL) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    if (!rt_exec_budget(ctx, ctx->mods[mi].fuel_budget, poll_budget,
                        &budget)) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    rt_put32(hdr, module_id);
    rt_put16(hdr + 4, maxout);
    rt_put16(hdr + 6, 0u);
    rc = rt_cmd_start(ctx, WPU_RT_OP_EXEC, hdr, 8u, in, total_in,
                      budget, &st);
    if (rc != WPU_OFFLOAD_OK)
        return rc;
    res = rt_rd32(WPU_RT_REG_RES0);
    olen = (uint32_t)rt_rd16(WPU_RT_REG_OUTLEN);
    ctx->last_result = res;
    rc = rt_check_and_drain(ctx, olen, maxout, out, out_cap, out_len);
    if (rc != WPU_OFFLOAD_OK) {
        if (result)
            *result = 0;
        if (out_len)
            *out_len = 0;
        return rc;
    }
    if (result)
        *result = res;
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    ctx->reason = WPU_RT_REASON_NONE;
    return WPU_OFFLOAD_OK;
}

/* ------------------------------------------------------------------ */
/* Streaming exec. */
int wpu_rt_exec_begin(wpu_rt_ctx *ctx, uint32_t module_id,
                      size_t max_out_len, uint32_t poll_budget)
{
    uint8_t hdr[8];
    uint8_t st = 0;
    uint32_t budget = 0, maxout;
    int mi, rc;

    if (ctx == NULL)
        return WPU_OFFLOAD_ERROR;
    if (!rt_owner_ok(ctx))
        return WPU_OFFLOAD_ERROR;
    if (!ctx->on_device)
        return WPU_OFFLOAD_SW;
    if (ctx->session_active) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_STATE;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    mi = rt_mod_find(ctx, module_id);
    if (mi < 0) {
        ctx->last_rt_err = WPU_RT_ERR_NO_MODULE;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    if (max_out_len > ctx->caps.max_output_bytes ||
        (uint32_t)max_out_len > ctx->mods[mi].mem_ceiling) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    maxout = (uint32_t)max_out_len;
    if (!rt_exec_budget(ctx, ctx->mods[mi].fuel_budget, poll_budget,
                        &budget)) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    rt_put32(hdr, module_id);
    rt_put16(hdr + 4, maxout);
    rt_put16(hdr + 6, 0u);
    rc = rt_stage_cmd(ctx, WPU_RT_OP_EXEC_BEGIN, hdr, 8u, budget, &st);
    if (rc != WPU_OFFLOAD_OK) {
        ctx->session_active = 0;
        return rc;
    }
    ctx->session_active = 1;
    ctx->session_module_id = module_id;
    ctx->session_max_out_len = maxout;
    ctx->last_result = 0;
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    ctx->reason = WPU_RT_REASON_NONE;
    return WPU_OFFLOAD_OK;
}

static int rt_abort_local_session(wpu_rt_ctx *ctx, uint32_t err_code)
{
    uint8_t st = 0;
    int rc = WPU_OFFLOAD_OK;
    if (ctx->on_device && ctx->lease_fd >= 0)
        rc = rt_stage_cmd(ctx, WPU_RT_OP_CANCEL, NULL, 0u,
                          WPU_RT_POLL_MIN, &st);
    if (rc == WPU_OFFLOAD_TIMEOUT)
        return rc;
    ctx->session_active = 0;
    ctx->session_max_out_len = 0;
    ctx->last_result = 0;
    ctx->last_rt_err = err_code;
    ctx->last_detail = 0;
    rt_set_err_reason(ctx, err_code);
    return WPU_OFFLOAD_ERROR;
}

int wpu_rt_exec_chunk(wpu_rt_ctx *ctx, const uint8_t *in, size_t len,
                      uint32_t poll_budget)
{
    uint8_t st = 0;
    uint32_t budget = 0, l, res, olen;
    int mi, rc;

    if (ctx == NULL)
        return WPU_OFFLOAD_ERROR;
    if (!rt_owner_ok(ctx))
        return WPU_OFFLOAD_ERROR;
    if (!ctx->on_device)
        return WPU_OFFLOAD_SW;
    if (!ctx->session_active) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_STATE;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    mi = rt_mod_find(ctx, ctx->session_module_id);
    if (mi < 0) {
        return rt_abort_local_session(ctx, WPU_RT_ERR_NO_MODULE);
    }
    if (len == 0u || len > ctx->caps.max_stream_chunk_bytes ||
        len > ctx->caps.stage_bytes ||
        (uint32_t)len > ctx->mods[mi].mem_ceiling ||
        in == NULL) {
        return rt_abort_local_session(ctx, len == 0u ?
                                      WPU_RT_ERR_BAD_PAYLOAD :
                                      WPU_S1F_ERR_TOO_BIG);
    }
    l = (uint32_t)len;
    if (!rt_exec_budget(ctx, ctx->mods[mi].fuel_budget, poll_budget,
                        &budget)) {
        return rt_abort_local_session(ctx, WPU_RT_ERR_BAD_PAYLOAD);
    }
    rc = rt_cmd_start(ctx, WPU_RT_OP_EXEC_CHUNK, in, l, NULL, 0UL,
                      budget, &st);
    if (rc != WPU_OFFLOAD_OK) {
        ctx->session_active = 0;
        ctx->session_max_out_len = 0;
        ctx->last_result = 0;
        return rc;
    }
    res = rt_rd32(WPU_RT_REG_RES0);
    olen = (uint32_t)rt_rd16(WPU_RT_REG_OUTLEN);
    if (olen != 0UL)
        return rt_abort_local_session(ctx, WPU_RT_ERR_BAD_PAYLOAD);
    ctx->last_result = res;
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    ctx->reason = WPU_RT_REASON_NONE;
    return WPU_OFFLOAD_OK;
}

int wpu_rt_exec_end(wpu_rt_ctx *ctx, uint8_t *out, size_t out_cap,
                    size_t *out_len, uint32_t *result, uint32_t poll_budget)
{
    uint8_t st = 0;
    uint32_t budget = 0, res, olen, maxout;
    int mi, rc;

    if (result)
        *result = 0;
    if (out_len)
        *out_len = 0;
    if (ctx == NULL)
        return WPU_OFFLOAD_ERROR;
    if (!rt_owner_ok(ctx))
        return WPU_OFFLOAD_ERROR;
    if (!ctx->on_device)
        return WPU_OFFLOAD_SW;
    if (!ctx->session_active) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_STATE;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    mi = rt_mod_find(ctx, ctx->session_module_id);
    if (mi < 0) {
        (void)rt_abort_local_session(ctx, WPU_RT_ERR_NO_MODULE);
        return WPU_OFFLOAD_ERROR;
    }
    if (!rt_exec_budget(ctx, ctx->mods[mi].fuel_budget, poll_budget,
                        &budget)) {
        (void)rt_abort_local_session(ctx, WPU_RT_ERR_BAD_PAYLOAD);
        return WPU_OFFLOAD_ERROR;
    }
    maxout = ctx->session_max_out_len;
    rc = rt_stage_cmd(ctx, WPU_RT_OP_EXEC_END, NULL, 0u, budget, &st);
    ctx->session_active = 0;
    ctx->session_max_out_len = 0;
    if (rc != WPU_OFFLOAD_OK) {
        ctx->last_result = 0;
        return rc;
    }
    res = rt_rd32(WPU_RT_REG_RES0);
    olen = (uint32_t)rt_rd16(WPU_RT_REG_OUTLEN);
    ctx->last_result = res;
    rc = rt_check_and_drain(ctx, olen, maxout, out, out_cap, out_len);
    if (rc != WPU_OFFLOAD_OK) {
        if (result)
            *result = 0;
        if (out_len)
            *out_len = 0;
        return rc;
    }
    if (result)
        *result = res;
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    ctx->reason = WPU_RT_REASON_NONE;
    return WPU_OFFLOAD_OK;
}

/* ------------------------------------------------------------------ */
/* Cancel (idle RT_CANCEL / busy CTRL.CANCEL), module-preserving. */
int wpu_rt_cancel(wpu_rt_ctx *ctx)
{
    uint8_t st = 0;
    int rc, ret = WPU_OFFLOAD_ERROR;
    int saved_errno = errno;

    if (ctx == NULL)
        goto out;
    if (!rt_owner_ok(ctx)) {
        ret = WPU_OFFLOAD_ERROR;
        goto out;
    }
    if (!ctx->on_device) {
        ret = WPU_OFFLOAD_SW;
        goto out;
    }
    st = rt_rd(WPU_RT_REG_STATUS);
    if ((st & WPU_RT_STATUS_BUSY) != 0u) {
        int r;
        uint32_t code;
        rt_wr(WPU_RT_REG_CTRL, WPU_RT_CTRL_CANCEL);
        r = rt_poll_status(WPU_RT_POLL_MIN, &st);
        if (r == 0) {
            ret = rt_timeout_teardown(ctx);
            goto out;
        }
        if (r == 1) {
            ctx->session_active = 0;
            ctx->session_max_out_len = 0;
            ctx->last_result = 0;
            ctx->last_rt_err = 0;
            ctx->last_detail = 0;
            ctx->reason = WPU_RT_REASON_NONE;
            ret = WPU_OFFLOAD_OK;
            goto out;
        }
        code = (uint32_t)(st & WPU_RT_STATUS_CODE_MASK);
        if (code == WPU_RT_ERR_CANCELLED) {
            ctx->session_active = 0;
            ctx->session_max_out_len = 0;
            ctx->last_result = 0;
            ctx->last_rt_err = code;
            ctx->last_detail = 0;
            ctx->reason = WPU_RT_REASON_CANCELLED;
            ret = WPU_OFFLOAD_OK;
            goto out;
        }
        ret = rt_device_error(ctx, st);
        goto out;
    }
    rc = rt_stage_cmd(ctx, WPU_RT_OP_CANCEL, NULL, 0u,
                      WPU_RT_POLL_MIN, &st);
    if (rc != WPU_OFFLOAD_OK) {
        ret = rc;
        goto out;
    }
    ctx->session_active = 0;
    ctx->session_max_out_len = 0;
    ctx->last_result = 0;
    ctx->last_rt_err = 0;
    ctx->last_detail = 0;
    ctx->reason = WPU_RT_REASON_NONE;
    ret = WPU_OFFLOAD_OK;
out:
    errno = saved_errno;
    return ret;
}

/* ------------------------------------------------------------------ */
/* Fallback helper contract. */
static int rt_run_stream_impl(wpu_rt_ctx *ctx,
                              const wpu_rt_stream_job_t *job)
{
    uint32_t chunk, total, off, n;
    int rc;

    if (ctx == NULL || job == NULL)
        return WPU_OFFLOAD_ERROR;
    if (!rt_owner_ok(ctx))
        return WPU_OFFLOAD_ERROR;
    if (!ctx->on_device)
        return WPU_OFFLOAD_SW;
    if (job->image != NULL) {
        rc = wpu_rt_load(ctx, job->image, job->image_len);
        if (rc != WPU_OFFLOAD_OK)
            return rc;
    }
    if (job->max_out_len > ctx->caps.max_output_bytes) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    if (job->chunk_size > ctx->caps.max_stream_chunk_bytes ||
        job->chunk_size > ctx->caps.stage_bytes) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    chunk = job->chunk_size == 0u ?
            ctx->caps.max_stream_chunk_bytes : (uint32_t)job->chunk_size;
    if (chunk == 0UL) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    total = (uint32_t)job->input_len;
    if (total != 0UL && job->input == NULL) {
        ctx->last_rt_err = WPU_RT_ERR_BAD_PAYLOAD;
        ctx->last_detail = 0;
        ctx->reason = WPU_RT_REASON_PROTOCOL;
        return WPU_OFFLOAD_ERROR;
    }
    rc = wpu_rt_exec_begin(ctx, job->module_id, job->max_out_len, 0UL);
    if (rc != WPU_OFFLOAD_OK)
        return rc;
    off = 0UL;
    while (off < total) {
        n = total - off;
        if (n > chunk)
            n = chunk;
        rc = wpu_rt_exec_chunk(ctx, job->input + off, (size_t)n, 0UL);
        if (rc != WPU_OFFLOAD_OK)
            return rc;
        off += n;
    }
    rc = wpu_rt_exec_end(ctx, job->out, job->out_cap, job->out_len,
                         job->result, 0UL);
    return rc;
}

int wpu_rt_run_stream_st(wpu_rt_ctx *ctx, const wpu_rt_stream_job_t *job,
                         wpu_offload_status_t *status_out)
{
    int rc = rt_run_stream_impl(ctx, job);
    if (status_out)
        *status_out = (wpu_offload_status_t)rc;
    return rc;
}

int wpu_rt_run_stream_fallback(wpu_rt_ctx *ctx,
                               const wpu_rt_stream_job_t *job,
                               wpu_offload_status_t *status_out,
                               wpu_rt_native_fn native, void *user)
{
    int rc;
    int saved_errno = errno;

    if (ctx == NULL || job == NULL) {
        errno = saved_errno;
        return -1;
    }
    rc = wpu_rt_open(ctx);
    if (rc == WPU_OFFLOAD_OK) {
        rc = rt_run_stream_impl(ctx, job);
        wpu_rt_close(ctx);
    }
    errno = saved_errno;
    if (rc == WPU_OFFLOAD_OK) {
        if (status_out)
            *status_out = WPU_OFFLOAD_OK;
        return 0;
    }
    if (status_out)
        *status_out = (wpu_offload_status_t)rc;
    if (native == NULL)
        return -1;
    return native(user, job);
}

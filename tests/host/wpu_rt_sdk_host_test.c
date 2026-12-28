/* A2-3984: host tests for the dynamic WPU runtime SDK client
 * (sdk/maux/common/wpu_rt.c) against the real host register model
 * firmware/wpu-runtime/src/wpu_rt_host.c, driven through a register-accurate
 * Slot-1 fast-plane adapter (RFC #125 v1.0).
 *
 *   scripts/test-wpu-rt-sdk-host.sh (plain + ASan/UBSan)
 *
 * Covers: zero MMIO writes on stock/CAPS=0x1F/WOZIX_NO_OFFLOAD probe+open;
 * INFO 0..13 exact caps and fail-closed signature/ABI/feature/limit
 * overrides (lease released, reset if owned); WOZIX_OFFLOAD_TRACE;
 * 0xA270 wpu_substr_build load/verify-failure/local-header-fail/one-shot/
 * streaming/unload; chunk-boundary invariance {1,7,512,4096} including N=0
 * and max_out_len=0; fuel exhaustion with module preserved; explicit and
 * default bounded poll timeouts (RESET + lease release + SW); idle/active/
 * busy CTRL.CANCEL preserving modules; dead/empty/stale-self/live lease
 * reclaim, .rlk contention, SIGKILL crash reclaim + stale generation reset;
 * fork-child rejection with zero hardware/fd/lease touch; the clean
 * fail-closed software-fallback wrapper (SW/no-card/disabled/contention/
 * timeout/runtime success); legal 65536-byte module mem_ceiling load/exec;
 * caller errno preservation across probe/open/close/cancel/timeout/fallback;
 * and shared in-process gate exclusion with wpu_slot1_stream (both ways). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <sys/stat.h>
/* sdk sys/wait.h shadows the host one; declare waitpid directly and
 * decode the Linux status word by hand. */
extern pid_t waitpid(pid_t pid, int *status, int options);

#include "wpu_rt_host.h"
#include "wpu_substr_mod.h"
#include <wpu_rt.h>
#include <wpu_slot1_stream.h>

static int checks, fails;
static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    }
}

/* ------------------------------------------------------------------ */
/* Register-accurate Slot-1 dynamic runtime adapter around wpu_rt_host. */
static wpu_rt_host_t g_host;
static uint8_t g_arena[WPU_RT_MAX_ARENA_BYTES];

static uint8_t g_id0 = 'W', g_id1 = 'P', g_slot = 1, g_caps = 0x3F;
static uint8_t g_status;       /* device STATUS byte (0/BUSY/DONE/ERR|code) */
static uint8_t g_op, g_lenlo, g_lenhi;
static uint8_t g_stage[4096];
static unsigned g_stage_len;
static uint32_t g_result_reg;
static uint32_t g_override_info[WPU_RT_INFO_SELECTOR_COUNT];
static uint8_t g_override_set[WPU_RT_INFO_SELECTOR_COUNT];
static int g_fake_hang;        /* next START stays BUSY forever */
static int g_hang_on_chunk;    /* trigger BUSY on Nth EXEC_CHUNK after reset */
static unsigned g_chunk_seen;
static int g_force_busy;       /* externally forced BUSY (busy cancel test) */
static int g_load_active;
static uint32_t g_load_id, g_load_total, g_load_recv;
static uint8_t g_load_buf[WPU_RT_MAX_MODULE_BYTES];
static unsigned g_writes, g_reset_writes;
static unsigned g_status_reads_total, g_status_reads_busy;

/* Device-side CTRL.RESET: preserve test-configured ID/CAPS/INFO overrides
 * and test counters/arming, reset register frontend + host model. */
static void adapter_device_reset(void)
{
    g_status = 0;
    g_op = g_lenlo = g_lenhi = 0;
    g_stage_len = 0;
    g_result_reg = 0;
    g_fake_hang = 0;
    g_chunk_seen = 0;
    g_force_busy = 0;
    g_load_active = 0;
    g_load_id = g_load_total = g_load_recv = 0;
    memset(g_stage, 0, sizeof g_stage);
    wpu_rt_host_reset(&g_host);
}

/* Full test-fixture reset (between test cases). */
static void adapter_reset_state(void)
{
    adapter_device_reset();
    memset(g_override_info, 0, sizeof g_override_info);
    memset(g_override_set, 0, sizeof g_override_set);
    g_writes = g_reset_writes = 0;
    g_status_reads_total = g_status_reads_busy = 0;
    g_id0 = 'W';
    g_id1 = 'P';
    g_slot = 1;
    g_caps = 0x3F;
    g_hang_on_chunk = 0;
    wpu_rt_host_init(&g_host, g_arena, sizeof g_arena);
    memset(g_arena, 0, sizeof g_arena);
}

static void set_override(unsigned sel, uint32_t val)
{
    if (sel < WPU_RT_INFO_SELECTOR_COUNT) {
        g_override_set[sel] = 1;
        g_override_info[sel] = val;
    }
}

static void clear_overrides(void)
{
    memset(g_override_info, 0, sizeof g_override_info);
    memset(g_override_set, 0, sizeof g_override_set);
}

uint8_t wpu_rts_reg_read(unsigned reg)
{
    switch (reg) {
    case 0:
        return g_id0;
    case 1:
        return g_id1;
    case 2:
        return g_slot;
    case 3:
        return g_caps;
    case 4:
        g_status_reads_total++;
        if ((g_status & 0x40u) != 0u)
            g_status_reads_busy++;
        return g_status;
    case 5:
        return 0;
    case 6:
        return wpu_rt_host_fifo_read(&g_host);
    case 7:
        return g_op;
    case 8:
        return g_lenlo;
    case 9:
        return g_lenhi;
    case 10:
        return (uint8_t)g_result_reg;
    case 11:
        return (uint8_t)(g_result_reg >> 8);
    case 12:
        return (uint8_t)(g_result_reg >> 16);
    case 13:
        return (uint8_t)(g_result_reg >> 24);
    case 14:
        return (uint8_t)g_host.out_len;
    case 15:
        return (uint8_t)(g_host.out_len >> 8);
    default:
        return 0;
    }
}

static uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t cmd_len(void)
{
    return (uint32_t)g_lenlo | ((uint32_t)g_lenhi << 8);
}

static void map_host_rc(int rc, int cancel_done)
{
    if (rc == 0 || (cancel_done && rc == WPU_RT_ERR_CANCELLED)) {
        g_status = 0x80u; /* DONE|OK */
        if (cancel_done) {
            g_result_reg = 0;
            g_host.out_len = 0;
        } else {
            g_result_reg = g_host.result;
        }
        return;
    }
    g_status = (uint8_t)(0x20u | ((uint32_t)rc & 0x1Fu));
    g_result_reg = g_host.last_detail;
}

static void adapter_execute(void)
{
    uint32_t len = cmd_len();
    uint8_t op = g_op;
    int rc = 0;

    if (len != g_stage_len) {
        g_status = 0x20u | 2u; /* ERR|LENGTH */
        g_result_reg = 0;
        g_stage_len = 0;
        return;
    }
    if (op == WPU_RT_OP_INFO) {
        /* START with OP=INFO is a no-op preserving prior result. */
        g_stage_len = 0;
        return;
    }
    if (op == WPU_RT_OP_EXEC_CHUNK && g_hang_on_chunk > 0) {
        g_chunk_seen++;
        if ((int)g_chunk_seen >= g_hang_on_chunk) {
            g_status = 0x40u; /* BUSY */
            g_stage_len = 0;
            return;
        }
    }
    if (g_fake_hang) {
        g_status = 0x40u; /* BUSY */
        g_stage_len = 0;
        return;
    }
    if (op >= 3u && op <= 8u) {
        /* Legacy Slot-1 streaming ops used only by the shared-gate test. */
        g_result_reg = 0;
        g_status = 0x80u;
        g_stage_len = 0;
        return;
    }
    switch (op) {
    case WPU_RT_OP_LOAD_BEGIN:
        if (len != 6u) {
            rc = WPU_RT_ERR_BAD_PAYLOAD;
            break;
        }
        if (g_host.session_active || g_load_active) {
            rc = WPU_RT_ERR_BAD_STATE;
            break;
        }
        {
            uint32_t id = rd32_le(g_stage);
            uint32_t total = (uint32_t)g_stage[4] |
                             ((uint32_t)g_stage[5] << 8);
            if (total == 0u || total > WPU_RT_MAX_MODULE_BYTES) {
                rc = WPU_S1F_ERR_TOO_BIG;
                break;
            }
            g_load_active = 1;
            g_load_id = id;
            g_load_total = total;
            g_load_recv = 0;
            g_result_reg = 0;
            g_status = 0x80u;
        }
        g_stage_len = 0;
        return;
    case WPU_RT_OP_LOAD_CHUNK:
        if (!g_load_active) {
            rc = WPU_RT_ERR_BAD_STATE;
            break;
        }
        if (len == 0u) {
            rc = WPU_S1F_ERR_LENGTH;
            break;
        }
        if (len > WPU_RT_MAX_LOAD_CHUNK_BYTES) {
            rc = WPU_S1F_ERR_TOO_BIG;
            break;
        }
        if (g_load_recv + len > g_load_total) {
            rc = WPU_S1F_ERR_OVERFLOW;
            break;
        }
        memcpy(g_load_buf + g_load_recv, g_stage, len);
        g_load_recv += len;
        g_result_reg = 0;
        g_status = 0x80u;
        g_stage_len = 0;
        return;
    case WPU_RT_OP_LOAD_END:
        if (!g_load_active) {
            rc = WPU_RT_ERR_BAD_STATE;
            break;
        }
        if (len != 0u) {
            rc = WPU_S1F_ERR_LENGTH;
            break;
        }
        if (g_load_recv != g_load_total) {
            g_load_active = 0;
            rc = WPU_RT_ERR_TRUNCATED;
            break;
        }
        g_load_active = 0;
        rc = wpu_rt_host_load(&g_host, g_load_buf, g_load_total);
        if (rc == 0) {
            g_result_reg = 0;
            g_status = 0x80u;
            g_stage_len = 0;
            return;
        }
        break;
    case WPU_RT_OP_LOAD_ABORT:
        g_load_active = 0;
        g_result_reg = 0;
        g_status = 0x80u;
        g_stage_len = 0;
        return;
    case WPU_RT_OP_EXEC:
        if (len < 8u) {
            rc = WPU_RT_ERR_BAD_PAYLOAD;
            break;
        }
        {
            uint32_t id = rd32_le(g_stage);
            uint32_t maxout = (uint32_t)g_stage[4] |
                              ((uint32_t)g_stage[5] << 8);
            uint32_t flags = (uint32_t)g_stage[6] |
                             ((uint32_t)g_stage[7] << 8);
            if (flags != 0u) {
                rc = WPU_RT_ERR_BAD_PAYLOAD;
                break;
            }
            rc = wpu_rt_host_exec_oneshot(&g_host, id, g_stage + 8,
                                          len - 8u, maxout);
            if (rc != 0)
                g_result_reg = g_host.last_detail;
        }
        break;
    case WPU_RT_OP_EXEC_BEGIN:
        if (len != 8u) {
            rc = WPU_RT_ERR_BAD_PAYLOAD;
            break;
        }
        {
            uint32_t id = rd32_le(g_stage);
            uint32_t maxout = (uint32_t)g_stage[4] |
                              ((uint32_t)g_stage[5] << 8);
            uint32_t flags = (uint32_t)g_stage[6] |
                             ((uint32_t)g_stage[7] << 8);
            if (flags != 0u) {
                rc = WPU_RT_ERR_BAD_PAYLOAD;
                break;
            }
            rc = wpu_rt_host_exec_begin(&g_host, id, maxout);
            if (rc != 0)
                g_result_reg = g_host.last_detail;
        }
        break;
    case WPU_RT_OP_EXEC_CHUNK:
        rc = wpu_rt_host_exec_chunk(&g_host, g_stage, len);
        if (rc != 0)
            g_result_reg = g_host.last_detail;
        break;
    case WPU_RT_OP_EXEC_END:
        if (len != 0u) {
            rc = WPU_S1F_ERR_LENGTH;
            break;
        }
        rc = wpu_rt_host_exec_end(&g_host);
        if (rc != 0)
            g_result_reg = g_host.last_detail;
        break;
    case WPU_RT_OP_CANCEL:
        if (len != 0u) {
            rc = WPU_S1F_ERR_LENGTH;
            break;
        }
        rc = wpu_rt_host_cancel(&g_host);
        map_host_rc(rc, 1);
        g_stage_len = 0;
        return;
    case WPU_RT_OP_UNLOAD:
        if (len != 4u) {
            rc = WPU_RT_ERR_BAD_PAYLOAD;
            break;
        }
        rc = wpu_rt_host_unload(&g_host, rd32_le(g_stage));
        if (rc != 0)
            g_result_reg = g_host.last_detail;
        break;
    default:
        rc = WPU_S1F_ERR_NO_OP;
        break;
    }
    g_stage_len = 0;
    map_host_rc(rc, 0);
}

void wpu_rts_reg_write(unsigned reg, uint8_t val)
{
    g_writes++;
    if ((g_status & 0x40u) != 0u && reg != 5u && reg != 4u)
        return;                 /* while BUSY only CTRL is accepted */
    switch (reg) {
    case 6: /* FIFO */
        if (g_stage_len < sizeof g_stage)
            g_stage[g_stage_len++] = val;
        break;
    case 7: /* OP */
        g_op = val;
        break;
    case 8: /* LENLO */
        g_lenlo = val;
        break;
    case 9: /* LENHI; INFO result latches synchronously */
        g_lenhi = val;
        if (g_op == WPU_RT_OP_INFO && (g_status & 0x40u) == 0u) {
            uint32_t sel = cmd_len();
            if (sel < WPU_RT_INFO_SELECTOR_COUNT && g_override_set[sel])
                g_result_reg = g_override_info[sel];
            else
                g_result_reg = wpu_rt_host_info(sel);
        }
        break;
    case 5: /* CTRL: RESET > CANCEL > CLEAR > START */
        if ((val & 0x01u) != 0u) {
            g_reset_writes++;
            adapter_device_reset();
            break;
        }
        if ((g_status & 0x40u) != 0u) {
            if ((val & 0x04u) != 0u) { /* busy CANCEL */
                (void)wpu_rt_host_cancel(&g_host);
                g_status = 0x20u | (uint8_t)WPU_RT_ERR_CANCELLED;
                g_result_reg = 0;
                g_stage_len = 0;
                g_force_busy = 0;
            } else if ((val & 0x02u) != 0u) {
                g_status = 0;
            }
            break;
        }
        if ((val & 0x04u) != 0u) {
            (void)wpu_rt_host_cancel(&g_host);
            g_status = 0x80u;
            g_result_reg = 0;
            g_stage_len = 0;
            break;
        }
        if ((val & 0x02u) != 0u) {
            g_status = 0;
            g_stage_len = 0;
            break;
        }
        if ((val & 0x80u) != 0u)
            adapter_execute();
        break;
    default:
        break;
    }
}

static void host_test_force_busy(void)
{
    g_status = 0x40u;
    g_force_busy = 1;
}

/* Legacy Slot-1 streaming host hooks share the same register adapter. */
uint8_t wpu_s1s_reg_read(unsigned reg) { return wpu_rts_reg_read(reg); }
void wpu_s1s_reg_write(unsigned reg, uint8_t val)
{
    wpu_rts_reg_write(reg, val);
}

/* ------------------------------------------------------------------ */
/* Lease/PID helpers. */
static char g_lease_path[256];
static const char *g_lease_path_ptr;

static void lease_paths_init(void)
{
    snprintf(g_lease_path, sizeof g_lease_path,
             "/tmp/wpu-rt-sdk-host-%ld.lck", (long)getpid());
    g_lease_path_ptr = g_lease_path;
    wpu_rt_set_lease_path(g_lease_path_ptr);
    wpu_s1_stream_set_lease_path(g_lease_path_ptr);
}

static void unlink_lease_files(void)
{
    char p[300];
    unlink(g_lease_path);
    snprintf(p, sizeof p, "%s.rlk", g_lease_path);
    unlink(p);
}

static int lease_exists(void)
{
    return access(g_lease_path, F_OK) == 0;
}

static void lease_write_text(const char *s)
{
    int fd = open(g_lease_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        size_t n = strlen(s);
        if (n > 0 && write(fd, s, n) < 0) { /* ignore */ }
        close(fd);
    }
}

static void rlk_write_text(const char *s)
{
    char p[300];
    int fd;
    snprintf(p, sizeof p, "%s.rlk", g_lease_path);
    fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        size_t n = strlen(s);
        if (n > 0 && write(fd, s, n) < 0) { /* ignore */ }
        close(fd);
    }
}

static int lease_read_pid(void)
{
    char buf[32];
    int fd = open(g_lease_path, O_RDONLY);
    ssize_t n;
    int i, v = 0;
    if (fd < 0)
        return -1;
    n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    for (i = 0; buf[i] >= '0' && buf[i] <= '9'; i++)
        v = v * 10 + (buf[i] - '0');
    return i == 0 ? -1 : v;
}

static int g_hook_pid, g_hook_live;
static int hook_pid_live(int pid)
{
    if (pid == g_hook_pid)
        return g_hook_live;
    return 0;
}

static void setup(void)
{
    unlink_lease_files();
    adapter_reset_state();
    wpu_rt_set_pid_live(NULL);
    wpu_s1_stream_set_pid_live(NULL);
    unsetenv("WOZIX_NO_OFFLOAD");
    unsetenv("WOZIX_OFFLOAD");
    unsetenv("WOZIX_OFFLOAD_TRACE");
    lease_paths_init();
}

/* ------------------------------------------------------------------ */
/* Fixture module + oracle. */
static const uint8_t g_lit[7] = { 'W', 'P', 'U', '-', 'R', 'T', '1' };
static uint8_t g_img[WPU_SUBSTR_MOD_MAX];
static uint32_t g_img_len;

static uint32_t oracle_count(const uint8_t *p, size_t n,
                             const uint8_t *lit, size_t l)
{
    uint32_t c = 0;
    size_t i;
    if (l == 0u || n < l)
        return 0;
    for (i = 0; i + l <= n; i++) {
        if (memcmp(p + i, lit, l) == 0)
            c++;
    }
    return c;
}

static void fill_pattern(uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = g_lit[i % sizeof g_lit];
}

static int run_stream(wpu_rt_ctx *ctx, uint32_t id,
                      const uint8_t *in, size_t n, size_t chunk,
                      size_t max_out, uint8_t *out, size_t out_cap,
                      size_t *out_len, uint32_t *result)
{
    int rc;
    size_t off = 0;
    rc = wpu_rt_exec_begin(ctx, id, max_out, 0);
    if (rc != WPU_OFFLOAD_OK)
        return rc;
    while (off < n) {
        size_t k = chunk;
        if (k > n - off)
            k = n - off;
        rc = wpu_rt_exec_chunk(ctx, in + off, k, 0);
        if (rc != WPU_OFFLOAD_OK)
            return rc;
        off += k;
    }
    return wpu_rt_exec_end(ctx, out, out_cap, out_len, result, 0);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* ------------------------------------------------------------------ */
static void test_probe_fail_closed_zero_writes(void)
{
    wpu_rt_ctx ctx;
    wpu_rt_caps_t caps;
    unsigned before;

    setup();
    g_caps = 0x1F; /* older firmware 412f79da */
    check(wpu_rt_probe() == 0, "CAPS=0x1F probe returns SW");
    check(g_writes == 0, "CAPS=0x1F probe makes zero MMIO writes");
    check(!lease_exists(), "CAPS=0x1F probe creates no lease");
    memset(&ctx, 0xA5, sizeof ctx);
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_SW,
          "CAPS=0x1F open returns SW");
    check(g_writes == 0, "CAPS=0x1F open makes zero MMIO writes");
    check(!lease_exists(), "CAPS=0x1F open creates no lease");
    check(ctx.reason == WPU_RT_REASON_OLD_FIRMWARE,
          "CAPS=0x1F open reason old-firmware");
    check(strcmp(wpu_rt_reason_string(&ctx), "old-firmware") == 0,
          "CAPS=0x1F reason string");
    check(strcmp(wpu_rt_route_string(&ctx), "sw") == 0,
          "CAPS=0x1F route string sw");
    wpu_rt_caps(&ctx, &caps);
    check(caps.signature == 0 && caps.stage_bytes == 0,
          "failed open exposes zero caps");

    setup();
    g_id0 = 0;
    g_id1 = 0;
    g_slot = 0;
    g_caps = 0;
    check(wpu_rt_probe() == 0, "stock/no-card probe returns SW");
    check(g_writes == 0, "stock probe makes zero MMIO writes");
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_SW, "stock open returns SW");
    check(g_writes == 0, "stock open makes zero MMIO writes");
    check(!lease_exists(), "stock open creates no lease");
    check(ctx.reason == WPU_RT_REASON_NO_CARD,
          "stock open reason no-card");

    setup();
    g_caps = 0x3F;
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    check(wpu_rt_probe() == 0, "WOZIX_NO_OFFLOAD probe returns SW");
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_SW,
          "WOZIX_NO_OFFLOAD open returns SW");
    check(g_writes == 0 && !lease_exists(),
          "WOZIX_NO_OFFLOAD zero writes/no lease");
    check(ctx.reason == WPU_RT_REASON_NO_OFFLOAD,
          "WOZIX_NO_OFFLOAD reason");
    unsetenv("WOZIX_NO_OFFLOAD");
    setenv("WOZIX_OFFLOAD", "0", 1);
    check(wpu_rt_probe() == 0, "WOZIX_OFFLOAD=0 probe returns SW");
    check(g_writes == 0, "WOZIX_OFFLOAD=0 zero writes");
    unsetenv("WOZIX_OFFLOAD");

    /* disallowed poll budget / caller errors do not touch hardware */
    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "valid open for arg test");
    before = g_writes;
    check(wpu_rt_exec(&ctx, 0xA270, NULL, 0, NULL, 0, NULL, NULL,
                      WPU_RT_POLL_LIMIT_MAX + 1) != WPU_OFFLOAD_OK,
          "poll budget over limit rejected");
    check(wpu_rt_load(&ctx, NULL, 0) != WPU_OFFLOAD_OK,
          "NULL module rejected");
    check(g_writes == before, "caller errors make zero writes");
    wpu_rt_close(&ctx);
    check(!lease_exists(), "arg-test close releases lease");
}

static void test_open_caps_info_trace(void)
{
    wpu_rt_ctx ctx, ctx2;
    wpu_rt_caps_t c;
    unsigned w0, r0;

    setup();
    g_caps = 0x3F;
    check(wpu_rt_probe() == 1, "CAPS=0x3F probe returns 1");
    check(g_writes == 0, "valid probe makes zero writes");
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "valid open succeeds");
    check(ctx.on_device == 1, "valid open on_device");
    check(ctx.route == WPU_RT_ROUTE_SLOT1, "valid open route slot1");
    check(strcmp(wpu_rt_route_string(&ctx), "slot1-rt-vm") == 0,
          "route string slot1-rt-vm");
    check(ctx.reason == WPU_RT_REASON_NONE, "valid open reason none");
    check(g_reset_writes >= 1, "open always issues CTRL.RESET");
    check(lease_exists(), "open creates lease");
    check(lease_read_pid() == (int)getpid(), "lease records our pid");
    wpu_rt_caps(&ctx, &c);
    check(c.signature == WPU_RT_SIGNATURE, "INFO0 signature");
    check(c.abi_version == 0x00000100u, "INFO1 ABI 1.0");
    check(c.max_module_bytes == 4208u, "INFO2 max module 4208");
    check(c.max_arena_bytes == 65536u, "INFO3 max arena 65536");
    check(c.max_instruction_budget == 1000000u, "INFO4 max fuel 1e6");
    check(c.max_stack_entries == 256u, "INFO5 max stack 256");
    check(c.max_load_chunk_bytes == 4096u, "INFO6 max load chunk 4096");
    check(c.max_stream_chunk_bytes == 4096u,
          "INFO7 max stream chunk 4096");
    check(c.max_exec_oneshot_bytes == 4088u, "INFO8 max oneshot 4088");
    check(c.max_output_bytes == 4096u, "INFO9 max output 4096");
    check(c.max_modules == 3u, "INFO10 max modules 3");
    check(c.stream_window_bytes == 4096u, "INFO11 stream window 4096");
    check(c.feature_flags == 0x07u, "INFO12 features 0x07");
    check(c.stage_bytes == 4096u, "INFO13 stage bytes 4096");

    /* in-process gate excludes a second runtime context without writes */
    w0 = g_writes;
    check(wpu_rt_open(&ctx2) == WPU_OFFLOAD_CONTENTION,
          "second in-process open CONTENTION");
    check(g_writes == w0, "in-process contention makes zero writes");
    check(lease_read_pid() == (int)getpid(),
          "in-process contention leaves lease ours");
    wpu_rt_close(&ctx2);
    check(lease_exists(), "closing contender leaves owner lease");

    r0 = g_reset_writes;
    check(wpu_rt_cancel(&ctx) == WPU_OFFLOAD_OK, "idle cancel OK");
    check(g_host.session_active == 0 && g_host.has_output == 0,
          "idle cancel clears pending state");
    (void)r0;
    wpu_rt_close(&ctx);
    check(!lease_exists(), "close unlinks lease");
    check(g_reset_writes >= 2, "close issues owner reset");

    /* INFO fail-closed matrix: release lease, reset if owned, SW */
    {
        struct { unsigned sel; uint32_t val; const char *name; } bad[] = {
            { WPU_RT_INFO_SIGNATURE, 0xDEADBEEFu, "bad signature" },
            { WPU_RT_INFO_ABI_VERSION, 0x00000200u, "unknown ABI major" },
            { WPU_RT_INFO_ABI_VERSION, 0x00010100u, "ABI high bits" },
            { WPU_RT_INFO_FEATURE_FLAGS, 0x01u, "missing cancel feature" },
            { WPU_RT_INFO_MAX_MODULE_BYTES, 0u, "zero max module" },
            { WPU_RT_INFO_MAX_MODULE_BYTES, 4209u, "max module too big" },
            { WPU_RT_INFO_MAX_OUTPUT_BYTES, 4097u, "max output too big" },
            { WPU_RT_INFO_STAGE_BYTES, 8192u, "stage bytes too big" }
        };
        size_t i;
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            setup();
            g_caps = 0x3F;
            check(wpu_rt_host_load(&g_host, g_img, g_img_len) == 0,
                  "preloaded host module for INFO mismatch");
            set_override(bad[i].sel, bad[i].val);
            check(wpu_rt_open(&ctx) == WPU_OFFLOAD_SW,
                  bad[i].name);
            check(!lease_exists(), "INFO mismatch releases lease");
            check(ctx.on_device == 0, "INFO mismatch off_device");
            check(ctx.reason == WPU_RT_REASON_INFO_MISMATCH,
                  "INFO mismatch reason");
            check(strcmp(wpu_rt_reason_string(&ctx), "info-mismatch") == 0,
                  "INFO mismatch reason string");
            check(g_reset_writes >= 2,
                  "INFO mismatch resets owned acquisition");
            check(g_host.loaded == 0,
                  "INFO mismatch reset invalidates preloaded module");
            wpu_rt_close(&ctx);
            check(!lease_exists(), "closing failed INFO ctx safe");
        }
        clear_overrides();
        setup();
        g_caps = 0x3F;
        check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK,
              "clean open after INFO mismatch matrix");
        wpu_rt_close(&ctx);
    }

    setup();
    g_caps = 0x3F;
    setenv("WOZIX_OFFLOAD_TRACE", "1", 1);
    check(wpu_rt_trace() == 1, "WOZIX_OFFLOAD_TRACE=1 true");
    setenv("WOZIX_OFFLOAD_TRACE", "0", 1);
    check(wpu_rt_trace() == 0, "WOZIX_OFFLOAD_TRACE=0 false");
    setenv("WOZIX_OFFLOAD_TRACE", "1", 1);
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "trace open OK");
    wpu_rt_trace_report("wpu_rt_test", &ctx);
    wpu_rt_close(&ctx);
    unsetenv("WOZIX_OFFLOAD_TRACE");
    check(wpu_rt_trace() == 0, "trace unset false");
}

static void test_load_verify_oneshot_unload(void)
{
    wpu_rt_ctx ctx;
    uint8_t in[512], bad[WPU_SUBSTR_MOD_MAX], out[8];
    uint32_t res = 0xDEADBEEF, oracle;
    size_t olen = 99;
    unsigned before;
    int rc;

    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "exec setup open");
    check(wpu_rt_load(&ctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
          "load 0xA270 module");
    check(g_host.loaded && g_host.hdr.module_id == WPU_SUBSTR_MODULE_ID,
          "host published 0xA270");

    /* local header validation rejects before any MMIO write */
    memcpy(bad, g_img, g_img_len);
    bad[0] ^= 0xFF;
    before = g_writes;
    check(wpu_rt_load(&ctx, bad, g_img_len) == WPU_OFFLOAD_ERROR,
          "bad header rejected");
    check(g_writes == before, "bad header makes zero device writes");
    check(ctx.reason == WPU_RT_REASON_MODULE_INVALID,
          "bad header reason module-invalid");
    before = g_writes;
    check(wpu_rt_load(&ctx, g_img, 10) == WPU_OFFLOAD_ERROR,
          "truncated local image rejected");
    check(g_writes == before, "truncated local image zero writes");

    /* device-side verify failure leaves published module unchanged */
    memcpy(bad, g_img, g_img_len);
    bad[g_img_len - 1] ^= 0xFF;
    rc = wpu_rt_load(&ctx, bad, g_img_len);
    check(rc == WPU_OFFLOAD_ERROR, "CRC-corrupt load fails");
    check(ctx.last_rt_err == WPU_RT_ERR_VERIFY,
          "verify failure last_rt_err=VERIFY");
    check(ctx.last_detail == WPU_ERR_FORMAT,
          "verify failure last_detail=FORMAT");
    check(strcmp(wpu_rt_reason_string(&ctx), "verify-fail") == 0,
          "verify failure reason string");
    check(g_host.loaded &&
          g_host.hdr.module_id == WPU_SUBSTR_MODULE_ID,
          "verify failure preserves published module");

    fill_pattern(in, sizeof in);
    oracle = oracle_count(in, sizeof in, g_lit, sizeof g_lit);
    check(wpu_rt_exec(&ctx, WPU_SUBSTR_MODULE_ID, in, sizeof in,
                      out, 4, &olen, &res, 0) == WPU_OFFLOAD_OK,
          "one-shot exec OK");
    check(res == oracle, "one-shot result matches oracle");
    check(olen == 4, "one-shot out_len=4");
    check(rd32_le(out) == oracle, "one-shot LE output matches count");
    check(ctx.last_result == oracle, "ctx last_result updated");
    check(g_host.out_pos == 4, "one-shot drained all output bytes");

    /* scalar-only one-shot: max_out_len comes from out_cap=0 */
    res = 0;
    olen = 99;
    check(wpu_rt_exec(&ctx, WPU_SUBSTR_MODULE_ID, in, sizeof in,
                      NULL, 0, &olen, &res, 0) == WPU_OFFLOAD_OK,
          "one-shot scalar-only OK");
    check(res == oracle && olen == 0, "scalar-only result/no output");

    /* wrong module id is clean ERROR, module stays loaded */
    check(wpu_rt_exec(&ctx, 0x1234u, in, sizeof in, out, 4,
                      &olen, &res, 0) == WPU_OFFLOAD_ERROR,
          "exec unknown module ERROR");
    check(ctx.last_rt_err == WPU_RT_ERR_NO_MODULE,
          "unknown module last_rt_err");
    check(g_host.loaded, "unknown module preserves loaded set");

    /* output buffer fail-closed: request max_out=4 but supply NULL out */
    check(wpu_rt_exec(&ctx, WPU_SUBSTR_MODULE_ID, in, sizeof in,
                      NULL, 4, &olen, &res, 0) == WPU_OFFLOAD_ERROR,
          "NULL output for 4-byte output fails");
    check(olen == 0 && res == 0, "failed output zeroes caller result");
    check(ctx.reason == WPU_RT_REASON_OUTPUT,
          "output failure reason");
    check(g_host.out_pos == g_host.out_len,
          "failed output drained device FIFO");
    check(wpu_rt_exec(&ctx, WPU_SUBSTR_MODULE_ID, in, 16,
                      out, 4, &olen, &res, 0) == WPU_OFFLOAD_OK,
          "exec recovers after output drain failure");

    check(wpu_rt_unload(&ctx, WPU_SUBSTR_MODULE_ID) == WPU_OFFLOAD_OK,
          "unload module OK");
    check(!g_host.loaded, "unload clears host module");
    check(wpu_rt_unload(&ctx, WPU_SUBSTR_MODULE_ID) == WPU_OFFLOAD_ERROR,
          "second unload ERROR");
    check(ctx.last_rt_err == WPU_RT_ERR_NO_MODULE,
          "second unload last_rt_err");
    check(wpu_rt_exec(&ctx, WPU_SUBSTR_MODULE_ID, in, 16, out, 4,
                      &olen, &res, 0) == WPU_OFFLOAD_ERROR,
          "exec after unload ERROR");
    wpu_rt_close(&ctx);
    check(!lease_exists(), "load/unload close releases lease");
}

static void test_streaming_and_boundaries(void)
{
    wpu_rt_ctx ctx;
    static uint8_t in[4096];
    static const size_t chunks[] = { 1, 7, 512, 4096 };
    uint8_t out[8];
    uint32_t oracle, res;
    size_t olen, i, off;
    unsigned before;
    int rc;

    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "stream open");
    check(wpu_rt_load(&ctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
          "stream load");
    fill_pattern(in, sizeof in);
    oracle = oracle_count(in, sizeof in, g_lit, sizeof g_lit);

    for (i = 0; i < sizeof chunks / sizeof chunks[0]; i++) {
        res = 0;
        olen = 0;
        memset(out, 0, sizeof out);
        rc = run_stream(&ctx, WPU_SUBSTR_MODULE_ID, in, sizeof in,
                        chunks[i], 4, out, sizeof out, &olen, &res);
        check(rc == WPU_OFFLOAD_OK, "stream chunk size OK");
        check(res == oracle, "stream chunk result invariant");
        check(olen == 4 && rd32_le(out) == oracle,
              "stream chunk output invariant");
    }

    /* zero-length stream input, all chunk sizes equivalent */
    for (i = 0; i < 2; i++) {
        res = 0xFFFFu;
        olen = 99;
        memset(out, 0xAA, sizeof out);
        rc = run_stream(&ctx, WPU_SUBSTR_MODULE_ID, NULL, 0,
                        chunks[i], 4, out, sizeof out, &olen, &res);
        check(rc == WPU_OFFLOAD_OK, "N=0 stream OK");
        check(res == 0, "N=0 result zero");
        check(olen == 4 && rd32_le(out) == 0, "N=0 zero output");
    }

    /* max_out_len=0 scalar-only streaming */
    res = 0;
    olen = 99;
    rc = run_stream(&ctx, WPU_SUBSTR_MODULE_ID, in, 64, 7, 0,
                    NULL, 0, &olen, &res);
    check(rc == WPU_OFFLOAD_OK, "stream scalar-only OK");
    check(res == oracle_count(in, 64, g_lit, sizeof g_lit),
          "stream scalar-only result");
    check(olen == 0, "stream scalar-only out_len 0");

    /* double EXEC_BEGIN rejected without writes; first session intact */
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "stream begin 1");
    before = g_writes;
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_ERROR, "nested begin rejected");
    check(ctx.last_rt_err == WPU_RT_ERR_BAD_STATE,
          "nested begin BAD_STATE");
    check(g_writes == before, "nested begin zero writes");
    /* zero-length chunk aborts active session via idle RT_CANCEL */
    check(wpu_rt_exec_chunk(&ctx, NULL, 0, 0) == WPU_OFFLOAD_ERROR,
          "zero-length chunk rejected");
    check(ctx.last_rt_err == WPU_RT_ERR_BAD_PAYLOAD,
          "zero-length chunk BAD_PAYLOAD");
    check(ctx.session_active == 0 && g_host.session_active == 0,
          "zero-length chunk aborts session");
    check(g_host.loaded, "chunk error preserves module");
    check(wpu_rt_exec_end(&ctx, out, 4, &olen, &res, 0) ==
          WPU_OFFLOAD_ERROR, "end without session rejected");
    check(ctx.last_rt_err == WPU_RT_ERR_BAD_STATE,
          "end without session BAD_STATE");

    /* streaming output fail-closed: session asks 4, caller gives cap 2 */
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "output-error begin");
    off = 0;
    while (off < sizeof in) {
        rc = wpu_rt_exec_chunk(&ctx, in + off, 512, 0);
        check(rc == WPU_OFFLOAD_OK, "output-error chunk OK");
        off += 512;
    }
    res = 99;
    olen = 99;
    check(wpu_rt_exec_end(&ctx, out, 2, &olen, &res, 0) ==
          WPU_OFFLOAD_ERROR, "small caller output cap fails");
    check(olen == 0 && res == 0, "failed end zeroes outputs");
    check(ctx.reason == WPU_RT_REASON_OUTPUT,
          "failed end reason output");
    check(g_host.out_pos == g_host.out_len, "failed end drained FIFO");
    check(g_host.loaded, "failed end preserves module");
    /* subsequent session still works */
    res = 0;
    olen = 0;
    rc = run_stream(&ctx, WPU_SUBSTR_MODULE_ID, in, 32, 7, 4,
                    out, 4, &olen, &res);
    check(rc == WPU_OFFLOAD_OK && res == oracle_count(in, 32, g_lit, 7),
          "stream recovers after output failure");
    wpu_rt_close(&ctx);
    check(!lease_exists(), "stream close releases lease");
}

static void test_fuel_cancel_timeout(void)
{
    wpu_rt_ctx ctx;
    uint8_t low[WPU_SUBSTR_MOD_MAX], out[8], small[64];
    uint32_t res;
    size_t olen;
    unsigned r0, b0, before;
    int rc;

    /* fuel exhaustion with low header budget (payload CRC unaffected) */
    setup();
    g_caps = 0x3F;
    memset(low, 0, sizeof low);
    memcpy(low, g_img, g_img_len);
    put_le32(low + 24, 5000u);
    fill_pattern(small, sizeof small);
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "fuel open");
    check(wpu_rt_load(&ctx, low, g_img_len) == WPU_OFFLOAD_OK,
          "low-fuel module loads");
    check(g_host.hdr.fuel_budget == 5000u, "host saw low fuel budget");
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "fuel begin");
    rc = WPU_OFFLOAD_OK;
    {
        size_t off = 0;
        static uint8_t big[4096];
        fill_pattern(big, sizeof big);
        while (off < sizeof big) {
            rc = wpu_rt_exec_chunk(&ctx, big + off, 512, 0);
            if (rc != WPU_OFFLOAD_OK)
                break;
            off += 512;
        }
    }
    check(rc == WPU_OFFLOAD_ERROR, "fuel exhaustion ERROR");
    check(ctx.last_rt_err == WPU_RT_ERR_FUEL, "fuel last_rt_err");
    check(ctx.last_detail == WPU_ERR_FUEL, "fuel last_detail");
    check(strcmp(wpu_rt_reason_string(&ctx), "fuel") == 0,
          "fuel reason string");
    check(ctx.session_active == 0 && g_host.session_active == 0,
          "fuel error aborts session");
    check(g_host.loaded, "fuel error preserves module");
    res = 99;
    olen = 99;
    check(run_stream(&ctx, WPU_SUBSTR_MODULE_ID, NULL, 0, 512, 4,
                     out, 4, &olen, &res) == WPU_OFFLOAD_OK,
          "low-fuel module still executes small workload");
    check(res == 0 && olen == 4 && rd32_le(out) == 0,
          "post-fuel small workload correct");
    check(wpu_rt_unload(&ctx, WPU_SUBSTR_MODULE_ID) == WPU_OFFLOAD_OK,
          "unload low-fuel module");
    wpu_rt_close(&ctx);

    /* idle cancel discards pending output and preserves module */
    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "cancel open");
    check(wpu_rt_load(&ctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
          "cancel load");
    res = 0;
    olen = 0;
    check(run_stream(&ctx, WPU_SUBSTR_MODULE_ID, small, sizeof small,
                     7, 4, out, 4, &olen, &res) == WPU_OFFLOAD_OK,
          "cancel prefill exec");
    check(g_host.has_output == 1, "prefill output pending");
    check(wpu_rt_cancel(&ctx) == WPU_OFFLOAD_OK, "idle cancel OK");
    check(g_host.has_output == 0 && g_host.out_len == 0 &&
          g_host.result == 0, "idle cancel discards pending output");
    check(g_host.loaded, "idle cancel preserves module");
    /* active session cancel */
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "active cancel begin");
    check(wpu_rt_exec_chunk(&ctx, small, sizeof small, 0) ==
          WPU_OFFLOAD_OK, "active cancel chunk");
    check(wpu_rt_cancel(&ctx) == WPU_OFFLOAD_OK, "active cancel OK");
    check(g_host.session_active == 0 && ctx.session_active == 0,
          "active cancel clears session");
    check(g_host.loaded, "active cancel preserves module");
    /* busy CTRL.CANCEL path */
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "busy cancel begin");
    check(wpu_rt_exec_chunk(&ctx, small, sizeof small, 0) ==
          WPU_OFFLOAD_OK, "busy cancel chunk");
    host_test_force_busy();
    check(wpu_rt_cancel(&ctx) == WPU_OFFLOAD_OK, "busy cancel OK");
    check(g_host.session_active == 0 && g_host.has_output == 0,
          "busy cancel aborts session/output");
    check(g_host.loaded, "busy cancel preserves module");
    check(wpu_rt_unload(&ctx, WPU_SUBSTR_MODULE_ID) == WPU_OFFLOAD_OK,
          "unload after cancels");
    wpu_rt_close(&ctx);

    /* explicit bounded poll timeout: RESET + lease release + SW */
    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "timeout open");
    check(wpu_rt_load(&ctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
          "timeout load");
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "timeout begin");
    r0 = g_reset_writes;
    b0 = g_status_reads_busy;
    g_fake_hang = 1;
    rc = wpu_rt_exec_chunk(&ctx, small, sizeof small, 100);
    check(rc == WPU_OFFLOAD_TIMEOUT, "explicit budget timeout");
    check(g_status_reads_busy - b0 == 100,
          "explicit budget reads exactly 100 STATUS polls");
    check(g_reset_writes > r0, "timeout issues CTRL.RESET");
    check(!lease_exists(), "timeout releases lease");
    check(ctx.on_device == 0 && ctx.failed == 1,
          "timeout marks ctx failed/off_device");
    check(ctx.reason == WPU_RT_REASON_TIMEOUT,
          "timeout reason");
    check(g_host.loaded == 0, "timeout reset invalidates module");
    before = g_writes;
    check(wpu_rt_exec_chunk(&ctx, small, sizeof small, 100) ==
          WPU_OFFLOAD_SW, "post-timeout chunk returns SW");
    check(g_writes == before, "post-timeout failed ctx makes zero writes");
    wpu_rt_close(&ctx);
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK,
          "fresh open after timeout succeeds");
    wpu_rt_close(&ctx);

    /* default poll budget = max(4096, 4*ceil(fuel/64)) = 62500 */
    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "default timeout open");
    check(wpu_rt_load(&ctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
          "default timeout load");
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "default timeout begin");
    g_fake_hang = 1;
    b0 = g_status_reads_busy;
    r0 = g_reset_writes;
    rc = wpu_rt_exec_chunk(&ctx, small, sizeof small, 0);
    check(rc == WPU_OFFLOAD_TIMEOUT, "default budget timeout");
    check(g_status_reads_busy - b0 == 62500,
          "default budget reads exactly 62500 polls");
    check(g_reset_writes > r0 && !lease_exists(),
          "default timeout resets/releases lease");
    wpu_rt_close(&ctx);
}

static void test_lease_reclaim_and_fork(void)
{
    wpu_rt_ctx ctx;
    unsigned r0, w0;

    /* dead-pid stale lease reclaim + stale generation RESET */
    setup();
    g_caps = 0x3F;
    check(wpu_rt_host_load(&g_host, g_img, g_img_len) == 0,
          "preload module before stale reclaim");
    lease_write_text("42\n");
    g_hook_pid = 42;
    g_hook_live = 0;
    wpu_rt_set_pid_live(hook_pid_live);
    r0 = g_reset_writes;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK,
          "dead-pid stale lease reclaimed");
    check(g_reset_writes == r0 + 1,
          "reclaim open issues exactly one reset");
    check(g_host.loaded == 0 && g_host.reset_gen == 1,
          "reclaim reset invalidates stale generation/module");
    check(lease_read_pid() == (int)getpid(),
          "reclaim lease now records us");
    wpu_rt_close(&ctx);
    check(!lease_exists(), "reclaim close unlinks lease");
    wpu_rt_set_pid_live(NULL);

    /* empty lease recovery */
    setup();
    g_caps = 0x3F;
    lease_write_text("");
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "empty lease reclaimed");
    check(lease_read_pid() == (int)getpid(), "empty lease owned");
    wpu_rt_close(&ctx);

    /* stale-self lease reclaim (in-process gate free) */
    setup();
    g_caps = 0x3F;
    {
        char buf[32];
        snprintf(buf, sizeof buf, "%ld\n", (long)getpid());
        lease_write_text(buf);
    }
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "stale-self lease reclaimed");
    check(lease_read_pid() == (int)getpid(), "stale-self owned");
    wpu_rt_close(&ctx);

    /* live lease contention: zero writes, lease untouched */
    setup();
    g_caps = 0x3F;
    lease_write_text("42\n");
    g_hook_pid = 42;
    g_hook_live = 1;
    wpu_rt_set_pid_live(hook_pid_live);
    w0 = g_writes;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_CONTENTION,
          "live lease returns CONTENTION");
    check(g_writes == w0, "live lease contention zero MMIO writes");
    check(lease_read_pid() == 42, "live lease untouched");
    check(ctx.reason == WPU_RT_REASON_CONTENTION,
          "live lease reason contention");
    check(strcmp(wpu_rt_reason_string(&ctx), "contention") == 0,
          "contention reason string");
    wpu_rt_close(&ctx);
    check(lease_read_pid() == 42, "close contender leaves live lease");
    g_hook_live = 0;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK,
          "contention resolves when owner dead");
    check(lease_read_pid() == (int)getpid(),
          "resolved lease owned by us");
    wpu_rt_close(&ctx);
    wpu_rt_set_pid_live(NULL);

    /* live reclaim-lock (.rlk) contention: zero hardware writes/no lease */
    setup();
    g_caps = 0x3F;
    rlk_write_text("42\n");
    g_hook_pid = 42;
    g_hook_live = 1;
    wpu_rt_set_pid_live(hook_pid_live);
    w0 = g_writes;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_CONTENTION,
          "live .rlk returns CONTENTION");
    check(g_writes == w0 && !lease_exists(),
          "live .rlk zero writes/no lease");
    g_hook_live = 0;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK,
          "dead .rlk reclaimed");
    wpu_rt_close(&ctx);
    wpu_rt_set_pid_live(NULL);

    /* SIGKILL crash reclaim (real liveness path, no hook) */
    {
        int pfd[2];
        pid_t child;
        int status = 0;
        pid_t w;
        char ch = 0;
        setup();
        g_caps = 0x3F;
        check(pipe(pfd) == 0, "pipe for SIGKILL test");
        child = fork();
        if (child == 0) {
            wpu_rt_ctx cctx;
            int ok;
            close(pfd[0]);
            ok = wpu_rt_open(&cctx) == WPU_OFFLOAD_OK;
            {
                char b = ok ? 'R' : 'E';
                if (write(pfd[1], &b, 1) != 1) { /* ignore */ }
            }
            close(pfd[1]);
            if (!ok)
                _exit(2);
            for (;;)
                pause();
        }
        check(child > 0, "fork child");
        close(pfd[1]);
        check(read(pfd[0], &ch, 1) == 1 && ch == 'R',
              "child opened runtime lease");
        close(pfd[0]);
        check(lease_exists() && lease_read_pid() == (int)child,
              "lease records child pid");
        check(kill(child, SIGKILL) == 0, "kill child");
        w = waitpid(child, &status, 0);
        check(w == child && (status & 0x7f) == SIGKILL,
              "child died by SIGKILL");
        check(lease_exists(), "crash leaves stale lease file");
        check(wpu_rt_host_load(&g_host, g_img, g_img_len) == 0,
              "preload stale-gen module after crash");
        r0 = g_reset_writes;
        check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK,
              "crash lease reclaimed");
        check(g_reset_writes == r0 + 1,
              "crash reclaim issues reset");
        check(g_host.loaded == 0,
              "crash reclaim invalidates stale module");
        check(lease_read_pid() == (int)getpid(),
              "crash reclaim owns lease");
        wpu_rt_close(&ctx);
        check(!lease_exists(), "crash reclaim close unlinks lease");
    }

    /* inherited fork ctx child: rejected, zero hardware/fd/lease touch */
    {
        int pfd[2];
        pid_t child;
        int status = 0;
        pid_t w;
        char ch = 0;
        uint8_t small[32], out[8];
        size_t olen;
        uint32_t res;
        setup();
        g_caps = 0x3F;
        fill_pattern(small, sizeof small);
        check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "fork guard open");
        check(wpu_rt_load(&ctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
              "fork guard load");
        check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
              WPU_OFFLOAD_OK, "fork guard begin parent session");
        check(pipe(pfd) == 0, "pipe for fork guard");
        child = fork();
        if (child == 0) {
            int ok = 1;
            unsigned start_w = g_writes;
            wpu_rt_ctx cctx = ctx;
            close(pfd[0]);
            if (wpu_rt_exec(&cctx, WPU_SUBSTR_MODULE_ID,
                            small, sizeof small, out, 4,
                            &olen, &res, 0) == WPU_OFFLOAD_OK)
                ok = 0;
            if (wpu_rt_exec_begin(&cctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
                WPU_OFFLOAD_OK)
                ok = 0;
            if (wpu_rt_exec_chunk(&cctx, small, sizeof small, 0) ==
                WPU_OFFLOAD_OK)
                ok = 0;
            if (wpu_rt_exec_end(&cctx, out, 4, &olen, &res, 0) ==
                WPU_OFFLOAD_OK)
                ok = 0;
            if (wpu_rt_cancel(&cctx) == WPU_OFFLOAD_OK)
                ok = 0;
            if (wpu_rt_load(&cctx, g_img, g_img_len) == WPU_OFFLOAD_OK)
                ok = 0;
            if (wpu_rt_unload(&cctx, WPU_SUBSTR_MODULE_ID) ==
                WPU_OFFLOAD_OK)
                ok = 0;
            if (g_writes != start_w)
                ok = 0;
            if (!lease_exists() || lease_read_pid() != (int)getppid())
                ok = 0;
            wpu_rt_close(&cctx);
            if (g_writes != start_w)
                ok = 0;
            if (!lease_exists() || lease_read_pid() != (int)getppid())
                ok = 0;
            {
                char b = ok ? 'K' : 'F';
                if (write(pfd[1], &b, 1) != 1) { /* ignore */ }
            }
            close(pfd[1]);
            _exit(ok ? 0 : 1);
        }
        check(child > 0, "fork guard child");
        close(pfd[1]);
        check(read(pfd[0], &ch, 1) == 1 && ch == 'K',
              "fork child rejected all ops with zero touch");
        close(pfd[0]);
        w = waitpid(child, &status, 0);
        check(w == child && (status & 0x7f) == 0 &&
              ((status >> 8) & 0xff) == 0,
              "fork child exited clean");
        check(lease_exists() && lease_read_pid() == (int)getpid(),
              "parent lease intact after fork child close");
        /* parent session was untouched; finish it normally */
        res = 0;
        olen = 0;
        check(wpu_rt_exec_chunk(&ctx, small, sizeof small, 0) ==
              WPU_OFFLOAD_OK, "parent chunk after fork guard");
        check(wpu_rt_exec_end(&ctx, out, 4, &olen, &res, 0) ==
              WPU_OFFLOAD_OK, "parent end after fork guard");
        check(res == oracle_count(small, sizeof small, g_lit, 7),
              "parent result after fork guard");
        wpu_rt_close(&ctx);
        check(!lease_exists(), "fork guard parent close releases lease");
    }
}

typedef struct {
    int calls;
    int ret;
    int seen_errno;
    uint32_t seen_result;
} native_state_t;

static int native_substr(void *user, const wpu_rt_stream_job_t *job)
{
    native_state_t *s = (native_state_t *)user;
    uint32_t c;
    s->seen_errno = errno;
    s->calls++;
    c = oracle_count(job->input, job->input_len, g_lit, sizeof g_lit);
    s->seen_result = c;
    if (job->result)
        *job->result = c;
    if (job->out_len)
        *job->out_len = 0;
    if (job->max_out_len == 4 && job->out != NULL &&
        job->out_cap >= 4 && job->out_len != NULL) {
        put_le32(job->out, c);
        *job->out_len = 4;
    } else if (job->max_out_len == 0 && job->out_len != NULL) {
        *job->out_len = 0;
    }
    return s->ret;
}

static void test_fallback_helper(void)
{
    wpu_rt_ctx ctx;
    static uint8_t in[4096];
    uint8_t out[8];
    size_t olen;
    uint32_t res, oracle;
    wpu_offload_status_t st;
    wpu_rt_stream_job_t job;
    native_state_t ns;
    unsigned before;
    int rc;

    fill_pattern(in, sizeof in);
    oracle = oracle_count(in, sizeof in, g_lit, sizeof g_lit);
    memset(&job, 0, sizeof job);
    job.module_id = WPU_SUBSTR_MODULE_ID;
    job.image = g_img;
    job.image_len = g_img_len;
    job.input = in;
    job.input_len = sizeof in;
    job.chunk_size = 512;
    job.max_out_len = 4;
    job.out = out;
    job.out_cap = sizeof out;
    job.out_len = &olen;
    job.result = &res;

    /* old firmware -> native result returned, zero hardware writes/lease */
    setup();
    g_caps = 0x1F;
    memset(&ns, 0, sizeof ns);
    ns.ret = 7;
    olen = 0;
    res = 0;
    st = WPU_OFFLOAD_OK;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 7 && st == WPU_OFFLOAD_SW,
          "fallback old firmware returns native result/status SW");
    check(ns.calls == 1 && res == oracle && olen == 4 &&
          rd32_le(out) == oracle, "fallback old firmware native output");
    check(g_writes == 0 && !lease_exists(),
          "fallback old firmware zero writes/no lease");

    /* no card -> native */
    setup();
    g_id0 = 0;
    g_id1 = 0;
    g_slot = 0;
    g_caps = 0;
    memset(&ns, 0, sizeof ns);
    st = WPU_OFFLOAD_OK;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 0 && st == WPU_OFFLOAD_SW && ns.calls == 1 &&
          res == oracle, "fallback no-card native path");
    check(g_writes == 0 && !lease_exists(),
          "fallback no-card zero writes/no lease");

    /* WOZIX_NO_OFFLOAD=1 -> native */
    setup();
    g_caps = 0x3F;
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    memset(&ns, 0, sizeof ns);
    st = WPU_OFFLOAD_OK;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 0 && st == WPU_OFFLOAD_SW && ns.calls == 1 &&
          res == oracle, "fallback disabled env native path");
    check(g_writes == 0 && !lease_exists(),
          "fallback disabled zero writes/no lease");
    unsetenv("WOZIX_NO_OFFLOAD");

    /* runtime success -> native not called, lease closed */
    setup();
    g_caps = 0x3F;
    memset(&ns, 0, sizeof ns);
    ns.ret = 9;
    st = WPU_OFFLOAD_SW;
    olen = 0;
    res = 0;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 0 && st == WPU_OFFLOAD_OK,
          "fallback runtime success status OK");
    check(ns.calls == 0, "fallback runtime success skips native");
    check(res == oracle && olen == 4 && rd32_le(out) == oracle,
          "fallback runtime result/output match oracle");
    check(!lease_exists(), "fallback runtime closes lease");
    check(g_host.loaded == 0, "fallback runtime close resets module");

    /* contention -> native from logical input start, lease untouched */
    setup();
    g_caps = 0x3F;
    lease_write_text("42\n");
    g_hook_pid = 42;
    g_hook_live = 1;
    wpu_rt_set_pid_live(hook_pid_live);
    memset(&ns, 0, sizeof ns);
    st = WPU_OFFLOAD_OK;
    before = g_writes;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 0 && st == WPU_OFFLOAD_CONTENTION && ns.calls == 1 &&
          res == oracle, "fallback contention native path");
    check(g_writes == before && lease_read_pid() == 42,
          "fallback contention zero writes/lease untouched");
    wpu_rt_set_pid_live(NULL);

    /* timeout mid-stream -> native fallback, lease released/reset */
    setup();
    g_caps = 0x3F;
    g_hang_on_chunk = 1;
    memset(&ns, 0, sizeof ns);
    ns.ret = 3;
    st = WPU_OFFLOAD_OK;
    olen = 0;
    res = 0;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 3 && st == WPU_OFFLOAD_TIMEOUT && ns.calls == 1,
          "fallback timeout native result/status");
    check(res == oracle && olen == 4 && rd32_le(out) == oracle,
          "fallback timeout native output correct");
    check(!lease_exists(), "fallback timeout releases lease");
    check(g_reset_writes >= 2, "fallback timeout reset device");
}

static void test_mem_ceiling_65536(void)
{
    wpu_rt_ctx ctx;
    static uint8_t in[WPU_RT_MAX_EXEC_ONESHOT_BYTES];
    uint8_t big[WPU_SUBSTR_MOD_MAX], out[8];
    uint32_t res, oracle;
    size_t olen;
    int rc;

    setup();
    g_caps = 0x3F;
    memset(big, 0, sizeof big);
    memcpy(big, g_img, g_img_len);
    put_le32(big + 16, 65536u); /* WPU_MEM_MAX: legal max mem_ceiling */
    fill_pattern(in, sizeof in);
    oracle = oracle_count(in, sizeof in, g_lit, sizeof g_lit);
    check(wpu_rt_host_info(WPU_RT_INFO_MAX_ARENA_BYTES) == 65536u,
          "host INFO3 max arena is 65536");
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "65536-ceiling open");
    check(wpu_rt_load(&ctx, big, g_img_len) == WPU_OFFLOAD_OK,
          "65536-ceiling module loads");
    check(g_host.hdr.mem_ceiling == 65536u,
          "host model saw 65536 mem_ceiling");
    res = 0;
    olen = 0;
    memset(out, 0, sizeof out);
    check(wpu_rt_exec(&ctx, WPU_SUBSTR_MODULE_ID, in, sizeof in,
                      out, 4, &olen, &res, 0) == WPU_OFFLOAD_OK,
          "65536-ceiling one-shot exec OK");
    check(res == oracle && olen == 4 && rd32_le(out) == oracle,
          "65536-ceiling one-shot oracle output");
    res = 0;
    olen = 0;
    memset(out, 0, sizeof out);
    rc = run_stream(&ctx, WPU_SUBSTR_MODULE_ID, in, sizeof in, 512,
                    4, out, sizeof out, &olen, &res);
    check(rc == WPU_OFFLOAD_OK && res == oracle && olen == 4 &&
          rd32_le(out) == oracle, "65536-ceiling streaming oracle output");
    check(wpu_rt_unload(&ctx, WPU_SUBSTR_MODULE_ID) == WPU_OFFLOAD_OK,
          "65536-ceiling unload OK");
    wpu_rt_close(&ctx);
    check(!lease_exists(), "65536-ceiling close releases lease");
}

static void test_errno_preservation(void)
{
    wpu_rt_ctx ctx;
    wpu_rt_stream_job_t job;
    native_state_t ns;
    static uint8_t in[512];
    uint8_t out[8];
    uint32_t res, oracle;
    size_t olen;
    wpu_offload_status_t st;
    unsigned w0, r0;
    int rc;
    const int sentinel = 1234;

    fill_pattern(in, sizeof in);
    oracle = oracle_count(in, sizeof in, g_lit, sizeof g_lit);
    memset(&job, 0, sizeof job);
    job.module_id = WPU_SUBSTR_MODULE_ID;
    job.image = g_img;
    job.image_len = g_img_len;
    job.input = in;
    job.input_len = sizeof in;
    job.chunk_size = 512;
    job.max_out_len = 4;
    job.out = out;
    job.out_cap = sizeof out;
    job.out_len = &olen;
    job.result = &res;

    /* Stock / CAPS=0x1F / disabled probe+open preserve errno. */
    setup();
    g_id0 = 0;
    g_id1 = 0;
    g_slot = 0;
    g_caps = 0;
    errno = sentinel;
    check(wpu_rt_probe() == 0 && errno == sentinel,
          "stock probe preserves errno");
    errno = sentinel;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_SW && errno == sentinel,
          "stock open preserves errno");
    check(ctx.reason == WPU_RT_REASON_NO_CARD,
          "stock open reason after errno test");
    errno = sentinel;
    wpu_rt_close(&ctx);
    check(errno == sentinel, "stock close preserves errno");

    setup();
    g_caps = 0x1F;
    errno = sentinel;
    check(wpu_rt_probe() == 0 && errno == sentinel,
          "CAPS=0x1F probe preserves errno");
    errno = sentinel;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_SW && errno == sentinel,
          "CAPS=0x1F open preserves errno");

    setup();
    g_caps = 0x3F;
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    errno = sentinel;
    check(wpu_rt_probe() == 0 && errno == sentinel,
          "disabled probe preserves errno");
    errno = sentinel;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_SW && errno == sentinel,
          "disabled open preserves errno");
    unsetenv("WOZIX_NO_OFFLOAD");

    /* Live lease contention: failed O_EXCL open must not leak EEXIST. */
    setup();
    g_caps = 0x3F;
    lease_write_text("42\n");
    g_hook_pid = 42;
    g_hook_live = 1;
    wpu_rt_set_pid_live(hook_pid_live);
    w0 = g_writes;
    errno = sentinel;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_CONTENTION &&
          errno == sentinel, "live-lease contention open preserves errno");
    check(g_writes == w0, "errno contention still zero writes");
    errno = sentinel;
    wpu_rt_close(&ctx);
    check(errno == sentinel, "contention close preserves errno");
    wpu_rt_set_pid_live(NULL);

    /* Stale reclaim: failed O_EXCL then unlink/reacquire preserves errno. */
    setup();
    g_caps = 0x3F;
    lease_write_text("42\n");
    g_hook_pid = 42;
    g_hook_live = 0;
    wpu_rt_set_pid_live(hook_pid_live);
    errno = sentinel;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK && errno == sentinel,
          "stale-reclaim open preserves errno");
    check(lease_read_pid() == (int)getpid(), "stale-reclaim owns lease");
    unlink(g_lease_path); /* force release readback open failure */
    r0 = g_reset_writes;
    errno = sentinel;
    wpu_rt_close(&ctx);
    check(errno == sentinel, "close after lease unlink preserves errno");
    check(g_reset_writes == r0 + 1 && !lease_exists(),
          "errno close still resets/releases");
    wpu_rt_set_pid_live(NULL);

    /* Timeout teardown with unlinked lease path: cleanup's failed open must
     * not overwrite the caller's errno. */
    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "errno timeout open");
    check(wpu_rt_load(&ctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
          "errno timeout load");
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "errno timeout begin");
    unlink(g_lease_path);
    g_fake_hang = 1;
    errno = sentinel;
    check(wpu_rt_exec_chunk(&ctx, in, 64, 100) == WPU_OFFLOAD_TIMEOUT &&
          errno == sentinel, "timeout teardown preserves errno");
    check(ctx.on_device == 0 && ctx.failed == 1 && !lease_exists(),
          "timeout teardown state after errno test");
    errno = sentinel;
    wpu_rt_close(&ctx);
    check(errno == sentinel, "failed-timeout close preserves errno");

    /* Idle/active/busy cancel preserves errno. */
    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&ctx) == WPU_OFFLOAD_OK, "errno cancel open");
    check(wpu_rt_load(&ctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
          "errno cancel load");
    check(run_stream(&ctx, WPU_SUBSTR_MODULE_ID, in, 64, 7, 4,
                     out, sizeof out, &olen, &res) == WPU_OFFLOAD_OK,
          "errno cancel prefill");
    errno = sentinel;
    check(wpu_rt_cancel(&ctx) == WPU_OFFLOAD_OK && errno == sentinel,
          "idle cancel preserves errno");
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "errno active cancel begin");
    check(wpu_rt_exec_chunk(&ctx, in, 64, 0) == WPU_OFFLOAD_OK,
          "errno active cancel chunk");
    errno = sentinel;
    check(wpu_rt_cancel(&ctx) == WPU_OFFLOAD_OK && errno == sentinel,
          "active cancel preserves errno");
    check(wpu_rt_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, 4, 0) ==
          WPU_OFFLOAD_OK, "errno busy cancel begin");
    check(wpu_rt_exec_chunk(&ctx, in, 64, 0) == WPU_OFFLOAD_OK,
          "errno busy cancel chunk");
    host_test_force_busy();
    errno = sentinel;
    check(wpu_rt_cancel(&ctx) == WPU_OFFLOAD_OK && errno == sentinel,
          "busy cancel preserves errno");
    wpu_rt_close(&ctx);

    /* Null/edge entry points preserve errno too. */
    errno = sentinel;
    check(wpu_rt_open(NULL) == WPU_OFFLOAD_ERROR && errno == sentinel,
          "NULL open preserves errno");
    errno = sentinel;
    wpu_rt_close(NULL);
    check(errno == sentinel, "NULL close preserves errno");
    errno = sentinel;
    check(wpu_rt_cancel(NULL) == WPU_OFFLOAD_ERROR && errno == sentinel,
          "NULL cancel preserves errno");
    errno = sentinel;
    check(wpu_rt_run_stream_fallback(NULL, &job, &st, native_substr, &ns) ==
          -1 && errno == sentinel, "NULL fallback preserves errno");

    /* Fallback restores the caller's errno immediately before native(). */
    setup();
    g_caps = 0x3F;
    lease_write_text("42\n");
    g_hook_pid = 42;
    g_hook_live = 1;
    wpu_rt_set_pid_live(hook_pid_live);
    memset(&ns, 0, sizeof ns);
    ns.ret = 7;
    olen = 0;
    res = 0;
    memset(out, 0, sizeof out);
    st = WPU_OFFLOAD_OK;
    errno = sentinel;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 7 && st == WPU_OFFLOAD_CONTENTION && ns.calls == 1 &&
          ns.seen_errno == sentinel && errno == sentinel &&
          res == oracle && olen == 4 && rd32_le(out) == oracle,
          "fallback contention native sees/preserves sentinel errno");
    wpu_rt_set_pid_live(NULL);

    setup();
    g_id0 = 0;
    g_id1 = 0;
    g_slot = 0;
    g_caps = 0;
    memset(&ns, 0, sizeof ns);
    olen = 0;
    res = 0;
    memset(out, 0, sizeof out);
    st = WPU_OFFLOAD_OK;
    errno = sentinel;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 0 && st == WPU_OFFLOAD_SW && ns.calls == 1 &&
          ns.seen_errno == sentinel && errno == sentinel &&
          res == oracle && olen == 4 && rd32_le(out) == oracle,
          "fallback stock native sees/preserves sentinel errno");

    setup();
    g_caps = 0x1F;
    memset(&ns, 0, sizeof ns);
    olen = 0;
    res = 0;
    memset(out, 0, sizeof out);
    st = WPU_OFFLOAD_OK;
    errno = sentinel;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 0 && st == WPU_OFFLOAD_SW && ns.calls == 1 &&
          ns.seen_errno == sentinel && errno == sentinel &&
          res == oracle && olen == 4 && rd32_le(out) == oracle,
          "fallback CAPS=0x1F native sees/preserves sentinel errno");

    setup();
    g_caps = 0x3F;
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    memset(&ns, 0, sizeof ns);
    olen = 0;
    res = 0;
    memset(out, 0, sizeof out);
    st = WPU_OFFLOAD_OK;
    errno = sentinel;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 0 && st == WPU_OFFLOAD_SW && ns.calls == 1 &&
          ns.seen_errno == sentinel && errno == sentinel &&
          res == oracle && olen == 4 && rd32_le(out) == oracle,
          "fallback disabled native sees/preserves sentinel errno");
    unsetenv("WOZIX_NO_OFFLOAD");

    setup();
    g_caps = 0x3F;
    memset(&ns, 0, sizeof ns);
    ns.ret = 9;
    olen = 0;
    res = 0;
    memset(out, 0, sizeof out);
    st = WPU_OFFLOAD_SW;
    errno = sentinel;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 0 && st == WPU_OFFLOAD_OK && ns.calls == 0 &&
          errno == sentinel && res == oracle && olen == 4 &&
          rd32_le(out) == oracle && !lease_exists(),
          "fallback runtime success preserves errno");

    setup();
    g_caps = 0x3F;
    g_hang_on_chunk = 1;
    memset(&ns, 0, sizeof ns);
    ns.ret = 3;
    olen = 0;
    res = 0;
    memset(out, 0, sizeof out);
    st = WPU_OFFLOAD_OK;
    errno = sentinel;
    rc = wpu_rt_run_stream_fallback(&ctx, &job, &st, native_substr, &ns);
    check(rc == 3 && st == WPU_OFFLOAD_TIMEOUT && ns.calls == 1 &&
          ns.seen_errno == sentinel && errno == sentinel &&
          res == oracle && olen == 4 && rd32_le(out) == oracle &&
          !lease_exists(),
          "fallback timeout native sees/preserves sentinel errno");
}

static void test_shared_gate_with_slot1_stream(void)
{
    wpu_rt_ctx rctx;
    wpu_s1_sha256_ctx sctx;
    unsigned w0, r0;

    /* Runtime owns the shared gate: legacy init contends, zero writes. */
    setup();
    g_caps = 0x3F;
    check(wpu_rt_open(&rctx) == WPU_OFFLOAD_OK, "shared gate rt open");
    w0 = g_writes;
    r0 = g_reset_writes;
    check(wpu_s1_sha256_init(&sctx) == WPU_OFFLOAD_CONTENTION,
          "legacy init contends on runtime gate");
    check(g_writes == w0 && g_reset_writes == r0,
          "legacy gate contention zero writes/reset");
    check(lease_exists() && lease_read_pid() == (int)getpid(),
          "legacy gate contention leaves runtime lease");
    check(wpu_rt_load(&rctx, g_img, g_img_len) == WPU_OFFLOAD_OK,
          "runtime load after legacy gate contention");
    check(wpu_rt_unload(&rctx, WPU_SUBSTR_MODULE_ID) == WPU_OFFLOAD_OK,
          "runtime unload after legacy gate contention");
    wpu_rt_close(&rctx);
    check(!lease_exists(), "runtime shared-gate close releases lease");

    /* Legacy owns the shared gate+lease: runtime open contends, zero writes. */
    setup();
    g_caps = 0x3F;
    check(wpu_s1_sha256_init(&sctx) == WPU_OFFLOAD_OK,
          "legacy init owns shared gate");
    check(sctx.on_device == 1 && sctx.route == WPU_S1_ROUTE_SLOT1,
          "legacy init on_device route slot1");
    check(lease_exists() && lease_read_pid() == (int)getpid(),
          "legacy shared gate records our pid");
    w0 = g_writes;
    r0 = g_reset_writes;
    check(wpu_rt_open(&rctx) == WPU_OFFLOAD_CONTENTION,
          "runtime open contends on legacy gate");
    check(g_writes == w0 && g_reset_writes == r0,
          "runtime gate contention zero writes/reset");
    check(lease_exists() && lease_read_pid() == (int)getpid(),
          "runtime gate contention leaves legacy lease");
    wpu_s1_sha256_abort(&sctx);
    check(!lease_exists() && sctx.lease_fd == -1,
          "legacy abort releases shared gate/lease");
    check(wpu_rt_open(&rctx) == WPU_OFFLOAD_OK,
          "runtime open succeeds after legacy abort");
    wpu_rt_close(&rctx);
    check(!lease_exists(), "runtime close after legacy abort releases lease");
}

int main(void)
{
    uint16_t ilen;

    lease_paths_init();
    ilen = wpu_substr_build(g_lit, sizeof g_lit, g_img, sizeof g_img);
    check(ilen > 48u && ilen <= WPU_SUBSTR_MOD_MAX,
          "build 0xA270 substring module");
    g_img_len = (uint32_t)ilen;
    check(rd32_le(g_img + 8) == WPU_SUBSTR_MODULE_ID,
          "built module id 0xA270");

    test_probe_fail_closed_zero_writes();
    test_open_caps_info_trace();
    test_load_verify_oneshot_unload();
    test_streaming_and_boundaries();
    test_fuel_cancel_timeout();
    test_lease_reclaim_and_fork();
    test_fallback_helper();
    test_mem_ceiling_65536();
    test_errno_preservation();
    test_shared_gate_with_slot1_stream();

    unlink_lease_files();
    if (fails == 0)
        printf("PASS: %d checks\n", checks);
    else
        printf("FAIL: %d of %d checks failed\n", fails, checks);
    return fails ? 1 : 0;
}

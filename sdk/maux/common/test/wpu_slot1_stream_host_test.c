/* A2-3696: host tests for wpu_slot1_stream.c against a fake Slot-1
 * fast-plane device (register semantics of firmware/wpu-rp2350 ops
 * 3-8 implemented here; digests computed with the SDK software cores
 * so device and SW routes are compared bit-for-bit).
 *
 *   cc -std=c99 -Wall -Wextra -Werror -DWPU_HOST_TEST -DWPU_S1_HOST_TEST \
 *     -Isdk/maux/include sdk/maux/common/{wpu_offload,offload,wpu_svc,\
 *     wpu_slot1_stream}.c sdk/maux/common/test/wpu_slot1_stream_host_test.c
 *   (repeat with -fsanitize=address,undefined; scripts/test-wpu-slot1-stream-host.sh)
 *
 * Covers: arbitrary-length chunked streaming 0..65536 B, file/pipe caller
 * routes, WOZIX_NO_OFFLOAD=1, two-process CONTENTION fallback, SIGKILL
 * dead-owner lease reclaim + CTRL.RESET, serialized reclaim vs a rival
 * stream process (LEASE-01 regression), empty-lease recovery, reclaim-lock
 * busy fallback, non-EEXIST open failure vs contention, orphan reclaim-lock
 * recovery (LOCK-01), stale-self lease reclaim (LEASE-06), unreadable lease
 * contention, creator/reclaimer empty-lease races (LEASE-05), bounded poll
 * timeout (RESET + lease release + SW restart), ERR_NO_STREAM recovery,
 * and WOZIX_OFFLOAD_TRACE=1 parsing. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
/* sdk sys/wait.h shadows the host one; declare waitpid directly and
 * decode the status word by hand (Linux WIFSIGNALED/WTERMSIG). */
extern pid_t waitpid(pid_t pid, int *status, int options);

#include <kstat.h>
#include <wpu.h>
#include <wpu_svc.h>
#include <errno.h>
#include <wpu_slot1_stream.h>

static int checks, fails;
static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) { ++fails; printf("FAIL: %s\n", what); }
}

/* --- stubs for wpu_offload.c host build --- */
static void *fake_base;
void wpu_set_mmio_base(void *base) { fake_base = base; }
void *wpu_mmio_base(void) { return fake_base; }
int maux_kstat_hw(struct maux_kstat_hw *out)
{
    memset(out, 0, sizeof *out);
    out->ver = MAUX_HW_VER;
    return 0;                    /* caps 0: MMIO_V1 ops stay software */
}

/* --- fake Slot-1 fast-plane device --- */
static uint8_t fake_caps = 0x1F;
static uint8_t fake_status;
static uint8_t fake_op, fake_lenlo, fake_lenhi;
static uint8_t stage[4096];
static unsigned stage_len;
static uint8_t outbuf[32];
static unsigned out_len, out_pos;
static wpu_sha256_ctx dev_sha;
static int dev_sha_active;
static uint32_t dev_crc;
static int dev_crc_active;
static int fake_hang;            /* START never completes */
static int fake_drop;            /* silently lose stream ctx after INIT */
static unsigned reset_count;

static void fake_reset_device(void)
{
    fake_status = 0;
    fake_op = fake_lenlo = fake_lenhi = 0;
    stage_len = out_len = out_pos = 0;
    dev_sha_active = 0;
    dev_crc_active = 0;
    fake_hang = fake_drop = 0;
    reset_count = 0;
}

uint8_t wpu_s1s_reg_read(unsigned reg)
{
    switch (reg) {
    case WPU_S1_REG_ID0: return (uint8_t)'W';
    case WPU_S1_REG_ID1: return (uint8_t)'P';
    case WPU_S1_REG_SLOT: return 1;
    case WPU_S1_REG_CAPS: return fake_caps;
    case WPU_S1_REG_STATUS: return fake_status;
    case WPU_S1_REG_OP: return fake_op;
    case WPU_S1_REG_LENLO: return fake_lenlo;
    case WPU_S1_REG_LENHI: return fake_lenhi;
    case WPU_S1_REG_OUTLEN: return (uint8_t)out_len;
    case WPU_S1_REG_OUTLEN + 1u: return (uint8_t)(out_len >> 8);
    case WPU_S1_REG_FIFO:
        if (out_pos < out_len)
            return outbuf[out_pos++];
        return 0;
    default:
        if (reg >= WPU_S1_REG_RES0 && reg < WPU_S1_REG_RES0 + 4u) {
            unsigned i = reg - WPU_S1_REG_RES0;
            return i < out_len ? outbuf[i] : 0;
        }
        return 0;
    }
}

static void fake_exec(void)
{
    unsigned len = fake_lenlo | ((unsigned)fake_lenhi << 8);
    out_len = out_pos = 0;
    fake_status = WPU_S1_STATUS_DONE;
    if (fake_hang) {
        fake_status = WPU_S1_STATUS_BUSY;
        return;
    }
    switch (fake_op) {
    case WPU_S1_OP_SHA256_INIT:
        wpu_sha256_init(&dev_sha);
        wpu_sha256_update(&dev_sha, stage, len);
        dev_sha_active = 1;
        if (fake_drop)
            dev_sha_active = 0;  /* rival RESET bumped reset_gen */
        break;
    case WPU_S1_OP_SHA256_UPDATE:
        if (!dev_sha_active) {
            fake_status = WPU_S1_STATUS_ERR | WPU_S1_ERR_NO_STREAM;
            break;
        }
        wpu_sha256_update(&dev_sha, stage, len);
        break;
    case WPU_S1_OP_SHA256_FINAL:
        if (!dev_sha_active) {
            fake_status = WPU_S1_STATUS_ERR | WPU_S1_ERR_NO_STREAM;
            break;
        }
        wpu_sha256_update(&dev_sha, stage, len);
        wpu_sha256_finish(&dev_sha, outbuf);
        out_len = 32;
        dev_sha_active = 0;
        break;
    case WPU_S1_OP_CRC32_INIT:
        dev_crc = 0xFFFFFFFFu;
        dev_crc = wpu_crc32_update_sw(dev_crc, stage, len);
        dev_crc_active = 1;
        break;
    case WPU_S1_OP_CRC32_UPDATE:
        if (!dev_crc_active) {
            fake_status = WPU_S1_STATUS_ERR | WPU_S1_ERR_NO_STREAM;
            break;
        }
        dev_crc = wpu_crc32_update_sw(dev_crc, stage, len);
        break;
    case WPU_S1_OP_CRC32_FINAL: {
        uint32_t v;
        if (!dev_crc_active) {
            fake_status = WPU_S1_STATUS_ERR | WPU_S1_ERR_NO_STREAM;
            break;
        }
        dev_crc = wpu_crc32_update_sw(dev_crc, stage, len);
        v = dev_crc ^ 0xFFFFFFFFu;
        outbuf[0] = (uint8_t)v;
        outbuf[1] = (uint8_t)(v >> 8);
        outbuf[2] = (uint8_t)(v >> 16);
        outbuf[3] = (uint8_t)(v >> 24);
        out_len = 4;
        dev_crc_active = 0;
        break;
    }
    default:
        fake_status = WPU_S1_STATUS_ERR | 1u;
        break;
    }
    stage_len = 0;
}

void wpu_s1s_reg_write(unsigned reg, uint8_t val)
{
    switch (reg) {
    case WPU_S1_REG_FIFO:
        if (stage_len < sizeof stage)
            stage[stage_len++] = val;
        break;
    case WPU_S1_REG_OP: fake_op = val; break;
    case WPU_S1_REG_LENLO: fake_lenlo = val; break;
    case WPU_S1_REG_LENHI: fake_lenhi = val; break;
    case WPU_S1_REG_CTRL:
        if ((val & WPU_S1_CTRL_RESET) != 0) {
            reset_count++;
            fake_status = 0;
            dev_sha_active = 0;
            dev_crc_active = 0;
            stage_len = out_len = out_pos = 0;
            fake_hang = 0;
        } else if ((val & WPU_S1_CTRL_START) != 0) {
            fake_exec();
        }
        break;
    default:
        break;
    }
}

/* A2-3755 failed-rewind injection: --wrap=lseek fails SEEK_SET only
 * while wrap_fail_setseek is set (other lseek calls pass through). */
extern off_t __real_lseek(int fd, off_t off, int whence);
static int wrap_fail_setseek;
off_t __wrap_lseek(int fd, off_t off, int whence)
{
    if (wrap_fail_setseek && whence == SEEK_SET) {
        errno = ESPIPE;
        return (off_t)-1;
    }
    return __real_lseek(fd, off, whence);
}

/* wpu_offload.c host reg hooks: delegate to the fake window. */
uint8_t wpu_reg_read(unsigned reg) { return wpu_s1s_reg_read(reg); }
void wpu_reg_write(unsigned reg, uint8_t val) { wpu_s1s_reg_write(reg, val); }

/* --- helpers --- */
static char lease_path[128];
static uint8_t pattern[70000];

static void fill_pattern(void)
{
    size_t i;
    for (i = 0; i < sizeof pattern; i++)
        pattern[i] = (uint8_t)(i * 31u + (i >> 7) * 7u + 3u);
}

static int write_tmp(const uint8_t *data, size_t len)
{
    char tmpl[] = "/tmp/wpu-s1-data-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0)
        return -1;
    if (len > 0 && write(fd, data, len) != (ssize_t)len) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    if (lseek(fd, 0, SEEK_SET) < 0)
        return -1;
    return fd;
}

/* RFC section 10 caller pattern (mirrors the sha256sum patch):
 * seekable -> HW attempt, rewind + caller SW on any failure. */
static int stream_file_sha(int fd, uint8_t md[32], int *route)
{
    off_t pos = lseek(fd, 0, SEEK_CUR);
    wpu_s1_sha256_ctx ctx;
    uint8_t buf[512];
    ssize_t n;
    int bad = 0;
    wpu_s1_sha256_init(&ctx);
    if (ctx.on_device && pos >= 0) {
        while ((n = read(fd, buf, sizeof buf)) > 0) {
            if (wpu_s1_sha256_update(&ctx, buf, (size_t)n) != 0) {
                bad = 1;
                break;
            }
        }
        if (n < 0) {
            wpu_s1_sha256_abort(&ctx);
            return -1;
        }
        if (!bad && wpu_s1_sha256_finish(&ctx, md) == 0) {
            *route = WPU_S1_ROUTE_SLOT1;
            return 0;
        }
        if (lseek(fd, pos, SEEK_SET) < 0)
            return -1;
    } else if (ctx.on_device) {
        wpu_s1_sha256_abort(&ctx);
    }
    {
        wpu_sha256_ctx sw;
        wpu_sha256_init(&sw);
        while ((n = read(fd, buf, sizeof buf)) > 0)
            wpu_sha256_update(&sw, buf, (size_t)n);
        if (n < 0)
            return -1;
        wpu_sha256_finish(&sw, md);
    }
    *route = WPU_S1_ROUTE_SW;
    return 0;
}

static int stream_file_crc(int fd, uint32_t *out, int *route)
{
    off_t pos = lseek(fd, 0, SEEK_CUR);
    wpu_s1_crc32_ctx ctx;
    uint8_t buf[512];
    ssize_t n;
    int bad = 0;
    wpu_s1_crc32_init(&ctx);
    if (ctx.on_device && pos >= 0) {
        while ((n = read(fd, buf, sizeof buf)) > 0) {
            if (wpu_s1_crc32_update(&ctx, buf, (size_t)n) != 0) {
                bad = 1;
                break;
            }
        }
        if (n < 0) {
            wpu_s1_crc32_abort(&ctx);
            return -1;
        }
        if (!bad && wpu_s1_crc32_finish(&ctx, out) == 0) {
            *route = WPU_S1_ROUTE_SLOT1;
            return 0;
        }
        if (lseek(fd, pos, SEEK_SET) < 0)
            return -1;
    } else if (ctx.on_device) {
        wpu_s1_crc32_abort(&ctx);
    }
    {
        uint32_t crc = 0xFFFFFFFFu;
        while ((n = read(fd, buf, sizeof buf)) > 0)
            crc = wpu_crc32_update_sw(crc, buf, (size_t)n);
        if (n < 0)
            return -1;
        *out = crc ^ 0xFFFFFFFFu;
    }
    *route = WPU_S1_ROUTE_SW;
    return 0;
}

static void test_sha_stream_sizes(void)
{
    static const size_t sizes[] = {0, 1, 63, 64, 511, 512, 1024, 4096,
                                   4097, 65536, 70000 - 4464};
    size_t si;
    for (si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
        size_t len = sizes[si], off = 0;
        wpu_s1_sha256_ctx ctx;
        uint8_t md[32], expect[32];
        wpu_offload_status_t st;
        wpu_sha256_sw(pattern, len, expect);
        st = wpu_s1_sha256_init(&ctx);
        check(st == WPU_OFFLOAD_OK && ctx.on_device &&
              ctx.route == WPU_S1_ROUTE_SLOT1, "sha init on device");
        while (off < len) {
            size_t n = 512;
            if (n > len - off)
                n = len - off;
            check(wpu_s1_sha256_update(&ctx, pattern + off, n) == 0,
                  "sha update 512B");
            off += n;
        }
        if (len == 0)
            check(wpu_s1_sha256_update(&ctx, pattern, 0) == 0, "sha upd 0");
        check(wpu_s1_sha256_finish(&ctx, md) == 0, "sha finish");
        check(memcmp(md, expect, 32) == 0, "sha digest == sw");
        check(access(lease_path, F_OK) != 0, "lease released at finish");
    }
}

static void test_crc_stream_sizes(void)
{
    static const size_t sizes[] = {0, 1, 511, 512, 4096, 5000, 65536};
    size_t si;
    for (si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
        size_t len = sizes[si], off = 0;
        wpu_s1_crc32_ctx ctx;
        uint32_t out = 0, expect;
        wpu_s1_crc32_init(&ctx);
        check(ctx.on_device && ctx.route == WPU_S1_ROUTE_SLOT1,
              "crc init on device");
        while (off < len) {
            size_t n = 512;
            if (n > len - off)
                n = len - off;
            check(wpu_s1_crc32_update(&ctx, pattern + off, n) == 0,
                  "crc update 512B");
            off += n;
        }
        expect = wpu_crc32_update_sw(0xFFFFFFFFu, pattern, len) ^ 0xFFFFFFFFu;
        check(wpu_s1_crc32_finish(&ctx, &out) == 0, "crc finish");
        check(out == expect, "crc == sw");
    }
}

static void test_fd_helpers(void)
{
    static const size_t sizes[] = {0, 1, 511, 512, 4097, 65536};
    size_t si;
    for (si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
        size_t len = sizes[si];
        uint8_t md[32], expect[32];
        uint32_t crc = 0, cexpect;
        int route = -1, fd = write_tmp(pattern, len);
        check(fd >= 0, "tmpfile");
        wpu_sha256_sw(pattern, len, expect);
        check(stream_file_sha(fd, md, &route) == 0, "sha fd ok");
        check(route == WPU_S1_ROUTE_SLOT1, "sha fd route slot1");
        check(memcmp(md, expect, 32) == 0, "sha fd digest");
        check(lseek(fd, 0, SEEK_SET) == 0, "rewind");
        cexpect = wpu_crc32_update_sw(0xFFFFFFFFu, pattern, len) ^ 0xFFFFFFFFu;
        check(stream_file_crc(fd, &crc, &route) == 0, "crc fd ok");
        check(route == WPU_S1_ROUTE_SLOT1, "crc fd route slot1");
        check(crc == cexpect, "crc fd digest");
        close(fd);
    }
    /* pipe: non-seekable -> software route, exact digest */
    {
        int p[2], route = -1;
        uint8_t md[32], expect[32];
        uint32_t crc = 0;
        check(pipe(p) == 0, "pipe");
        check(write(p[1], pattern, 5000) == 5000, "pipe write");
        close(p[1]);
        wpu_sha256_sw(pattern, 5000, expect);
        check(stream_file_sha(p[0], md, &route) == 0, "sha pipe ok");
        check(route == WPU_S1_ROUTE_SW, "sha pipe route sw");
        check(memcmp(md, expect, 32) == 0, "sha pipe digest");
        close(p[0]);
        check(pipe(p) == 0, "pipe2");
        check(write(p[1], pattern, 5000) == 5000, "pipe2 write");
        close(p[1]);
        check(stream_file_crc(p[0], &crc, &route) == 0, "crc pipe ok");
        check(route == WPU_S1_ROUTE_SW, "crc pipe route sw");
        check(crc == (wpu_crc32_update_sw(0xFFFFFFFFu, pattern, 5000) ^
                      0xFFFFFFFFu), "crc pipe digest");
        close(p[0]);
    }
}

static void test_no_offload(void)
{
    wpu_s1_sha256_ctx ctx;
    uint8_t md[32], expect[32];
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    wpu_sha256_sw(pattern, 1000, expect);
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_SW, "no-offload init SW");
    check(!ctx.on_device && ctx.route == WPU_S1_ROUTE_SW, "no-offload route");
    check(wpu_s1_sha256_update(&ctx, pattern, 1000) != 0,
          "no-offload ctx defers to caller SW");
    wpu_sha256_sw(pattern, 1000, md);
    check(memcmp(md, expect, 32) == 0, "no-offload digest");
    check(access(lease_path, F_OK) != 0, "no-offload takes no lease");
    unsetenv("WOZIX_NO_OFFLOAD");
    setenv("WOZIX_OFFLOAD", "0", 1);
    check(wpu_s1_stream_probe() == 0, "WOZIX_OFFLOAD=0 probe off");
    unsetenv("WOZIX_OFFLOAD");
    check(wpu_s1_stream_probe() == 1, "probe back on");
}

static void test_trace_env(void)
{
    unsetenv("WOZIX_OFFLOAD_TRACE");
    check(!wpu_s1_stream_trace(), "trace unset");
    setenv("WOZIX_OFFLOAD_TRACE", "1", 1);
    check(wpu_s1_stream_trace(), "trace =1");
    setenv("WOZIX_OFFLOAD_TRACE", "yes", 1);
    check(!wpu_s1_stream_trace(), "trace exact-match only");
    unsetenv("WOZIX_OFFLOAD_TRACE");
}

static void test_timeout(void)
{
    wpu_s1_sha256_ctx ctx;
    uint8_t md[32], expect[32];
    unsigned resets_before;
    wpu_sha256_sw(pattern, 2048, expect);
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "timeout init ok");
    fake_hang = 1;
    resets_before = reset_count;
    check(wpu_s1_sha256_update(&ctx, pattern, 512) != 0, "timeout upd fails");
    check(ctx.failed && !ctx.on_device, "timeout ctx failed");
    check(reset_count > resets_before, "timeout asserts RESET");
    check(access(lease_path, F_OK) != 0, "timeout releases lease");
    fake_hang = 0;
    /* fd helper: hang at INIT -> internal SW restart, exact digest */
    fake_hang = 1;
    {
        int fd = write_tmp(pattern, 2048), route = -1;
        check(fd >= 0, "timeout tmpfile");
        check(stream_file_sha(fd, md, &route) == 0, "timeout fd ok (sw)");
        check(route == WPU_S1_ROUTE_SW, "timeout fd route sw");
        check(memcmp(md, expect, 32) == 0, "timeout fd digest");
        close(fd);
    }
    fake_hang = 0;
    fake_reset_device();
}

static void test_err_no_stream(void)
{
    wpu_s1_sha256_ctx ctx;
    uint8_t md[32], expect[32];
    fake_drop = 1;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "drop init ok");
    check(wpu_s1_sha256_update(&ctx, pattern, 512) != 0, "drop upd fails");
    check(ctx.failed, "drop ctx failed");
    check(access(lease_path, F_OK) != 0, "drop releases lease");
    fake_drop = 0;
    wpu_sha256_sw(pattern, 1024, expect);
    /* recovery: fresh stream exact */
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "recover init");
    check(wpu_s1_sha256_update(&ctx, pattern, 1024) == 0, "recover upd");
    check(wpu_s1_sha256_finish(&ctx, md) == 0, "recover finish");
    check(memcmp(md, expect, 32) == 0, "recover digest");
    /* fd helper under drop: internal SW restart exact */
    fake_drop = 1;
    {
        int fd = write_tmp(pattern, 1024), route = -1;
        check(stream_file_sha(fd, md, &route) == 0, "drop fd ok");
        check(route == WPU_S1_ROUTE_SW, "drop fd route sw");
        check(memcmp(md, expect, 32) == 0, "drop fd digest");
        close(fd);
    }
    fake_drop = 0;
    fake_reset_device();
}

/* LEASE-02: a mid-stream read error must abort the hardware context and
 * release the lease before the caller returns; a directory fd proves a
 * lseekable descriptor whose read() fails (EISDIR). */
static void test_read_error_abort(void)
{
    int fd, route = -1;
    uint8_t md[32];
    uint32_t crc = 0;
    unlink(lease_path);
    fd = open(".", O_RDONLY);
    check(fd >= 0, "read-error dir open");
    check(stream_file_sha(fd, md, &route) == -1, "read-error sha returns -1");
    check(access(lease_path, F_OK) != 0,
          "read-error sha aborts and releases lease");
    close(fd);
    fd = open(".", O_RDONLY);
    check(fd >= 0, "read-error dir reopen");
    check(stream_file_crc(fd, &crc, &route) == -1,
          "read-error crc returns -1");
    check(access(lease_path, F_OK) != 0,
          "read-error crc aborts and releases lease");
    close(fd);
}

static void test_contention_and_sigkill(void)
{
    int syncpipe[2];
    pid_t child;
    char byte;
    wpu_s1_sha256_ctx ctx;
    uint8_t md[32], expect[32];
    unsigned resets_before;
    int status;

    wpu_sha256_sw(pattern, 4096, expect);
    check(pipe(syncpipe) == 0, "sync pipe");
    child = fork();
    check(child >= 0, "fork");
    if (child == 0) {
        wpu_s1_sha256_ctx cctx;
        close(syncpipe[0]);
        if (wpu_s1_sha256_init(&cctx) != WPU_OFFLOAD_OK)
            _exit(3);
        (void)wpu_s1_sha256_update(&cctx, pattern, 512);
        (void)!write(syncpipe[1], "R", 1);
        close(syncpipe[1]);
        sleep(10);
        _exit(4);                /* unreachable when SIGKILLed */
    }
    close(syncpipe[1]);
    check(read(syncpipe[0], &byte, 1) == 1, "child holds lease");
    close(syncpipe[0]);

    /* live owner: parent must contend to software, exact digest */
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_CONTENTION,
          "live owner -> CONTENTION");
    check(!ctx.on_device, "contention route SW");
    wpu_sha256_sw(pattern, 4096, md);
    check(memcmp(md, expect, 32) == 0, "cont digest exact (caller SW)");

    /* SIGKILL the owner: kernel closes its fds; pid dies; reclaim. */
    check(kill(child, SIGKILL) == 0, "sigkill child");
    check(waitpid(child, &status, 0) == child, "reap child");
    check((status & 0x7F) != 0 && (status & 0x7F) != 0x7F && (status & 0x7F) == SIGKILL, "child killed");

    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "reclaim init ok");
    check(ctx.on_device && ctx.route == WPU_S1_ROUTE_SLOT1, "reclaim slot1");
    check(reset_count > resets_before, "reclaim asserts CTRL.RESET");
    check(wpu_s1_sha256_update(&ctx, pattern, 4096) == 0, "reclaim upd");
    check(wpu_s1_sha256_finish(&ctx, md) == 0, "reclaim finish");
    check(memcmp(md, expect, 32) == 0, "reclaim digest exact");
    check(access(lease_path, F_OK) != 0, "lease gone after reclaim finish");
}

/* --- A2-3706 LEASE-01/03/04 regression coverage --- */
static int hook_pid, hook_live, hook_calls;
static int simple_live_hook(int pid)
{
    if (pid != hook_pid)
        return 0;
    hook_calls++;
    return hook_live;
}

static int write_lease_file(const char *path, const char *content)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ssize_t n = (ssize_t)strlen(content);
    if (fd < 0)
        return -1;
    if (n > 0 && write(fd, content, (size_t)n) != n) {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static int lease_pid_is_self(void)
{
    char buf[32];
    int fd = open(lease_path, O_RDONLY);
    ssize_t n;
    int v = 0, i = 0;
    if (fd < 0)
        return 0;
    n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    while (buf[i] >= '0' && buf[i] <= '9') {
        v = v * 10 + (buf[i] - '0');
        i++;
    }
    return v == (int)getpid();
}

static void test_stale_empty_lock_paths(void)
{
    wpu_s1_sha256_ctx ctx;
    uint8_t md[32], expect[32];
    unsigned resets_before;
    char rpath[160];
    wpu_sha256_sw(pattern, 2048, expect);

    /* dead pid + kstat/liveness hook says dead -> reclaim + RESET */
    wpu_s1_stream_set_pid_live(simple_live_hook);
    hook_pid = 42;
    hook_live = 0;
    hook_calls = 0;
    unlink(lease_path);
    check(write_lease_file(lease_path, "42\n") == 0, "stale dead lease write");
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "stale dead reclaim init");
    check(ctx.on_device && lease_pid_is_self(), "stale dead lease is ours");
    check(reset_count > resets_before, "stale dead reclaim RESET");
    check(wpu_s1_sha256_update(&ctx, pattern, 2048) == 0, "stale dead upd");
    check(wpu_s1_sha256_finish(&ctx, md) == 0, "stale dead finish");
    check(memcmp(md, expect, 32) == 0, "stale dead digest");
    check(access(lease_path, F_OK) != 0, "stale dead lease released");

    /* empty lease (owner killed between create and pid write): recover */
    unlink(lease_path);
    check(write_lease_file(lease_path, "") == 0, "empty lease write");
    hook_calls = 0;
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "empty lease reclaim init");
    check(ctx.on_device && lease_pid_is_self(), "empty lease is ours");
    check(reset_count > resets_before, "empty lease reclaim RESET");
    check(wpu_s1_sha256_update(&ctx, pattern, 2048) == 0, "empty lease upd");
    check(wpu_s1_sha256_finish(&ctx, md) == 0, "empty lease finish");
    check(memcmp(md, expect, 32) == 0, "empty lease digest");
    check(hook_calls == 0, "empty lease never probes pid");

    /* reclaim lock owned by a live pid: no unlink, no reset, CONTENTION */
    unlink(lease_path);
    check(write_lease_file(lease_path, "42\n") == 0, "rlock lease write");
    snprintf(rpath, sizeof rpath, "%s.rlk", lease_path);
    unlink(rpath);
    check(write_lease_file(rpath, "43\n") == 0, "rlock create");
    hook_pid = 43;
    hook_live = 1;
    hook_calls = 0;
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_CONTENTION,
          "live reclaim lock -> CONTENTION");
    check(!ctx.on_device && hook_calls == 1,
          "live reclaim lock probes lock owner liveness");
    check(reset_count == resets_before, "busy reclaim lock no RESET");
    {
        char buf[16];
        int fd = open(lease_path, O_RDONLY);
        ssize_t n = fd >= 0 ? read(fd, buf, sizeof buf - 1) : -1;
        if (fd >= 0)
            close(fd);
        check(n == 3 && memcmp(buf, "42\n", 3) == 0,
              "busy reclaim lock leaves stale lease intact");
    }
    unlink(rpath);
    hook_pid = 42;
    hook_live = 0;
    hook_calls = 0;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "reclaim after rlock free");
    check(ctx.on_device && hook_calls == 1, "reclaim probes pid after rlock free");
    wpu_s1_sha256_abort(&ctx);
    check(access(lease_path, F_OK) != 0, "reclaim abort releases lease");

    /* non-EEXIST open failure is SW, not CONTENTION (LEASE-03) */
    wpu_s1_stream_set_lease_path("/nonexistent-a2-3706-dir/lease.lck");
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_SW,
          "non-EEXIST lease open -> SW");
    check(!ctx.on_device && ctx.route == WPU_S1_ROUTE_SW,
          "non-EEXIST route SW");
    check(reset_count == resets_before, "non-EEXIST no RESET");
    wpu_s1_stream_set_lease_path(lease_path);
    /* gate must have been released: fresh init succeeds immediately */
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "gate free after open fail");
    wpu_s1_sha256_abort(&ctx);
    wpu_s1_stream_set_pid_live(NULL);
    unlink(lease_path);
    unlink(rpath);
}

/* LOCK-01: an orphaned reclaim lock (.rlk) whose owner pid is dead must
 * be broken so a stale lease can still be reclaimed.  An EMPTY .rlk is
 * CONTENTION (A2-3724 LEASE-07): it may be a live creator between O_EXCL
 * create and pid write, so it must never be broken. */
static void test_orphan_reclaim_lock(void)
{
    wpu_s1_sha256_ctx ctx;
    uint8_t md[32], expect[32];
    unsigned resets_before;
    char rpath[160];

    snprintf(rpath, sizeof rpath, "%s.rlk", lease_path);
    wpu_sha256_sw(pattern, 2048, expect);
    unlink(lease_path);
    unlink(rpath);
    check(write_lease_file(lease_path, "42\n") == 0, "orphan lease write");
    check(write_lease_file(rpath, "43\n") == 0, "orphan rlock write");
    wpu_s1_stream_set_pid_live(simple_live_hook);
    hook_pid = 99;             /* no matching pid: all owners dead */
    hook_live = 0;
    hook_calls = 0;
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "orphan rlock broken");
    check(ctx.on_device && lease_pid_is_self(), "orphan rlock lease ours");
    check(reset_count > resets_before, "orphan rlock RESET");
    check(access(rpath, F_OK) != 0, "orphan rlock removed");
    check(wpu_s1_sha256_update(&ctx, pattern, 2048) == 0, "orphan upd");
    check(wpu_s1_sha256_finish(&ctx, md) == 0, "orphan finish");
    check(memcmp(md, expect, 32) == 0, "orphan digest");
    check(access(lease_path, F_OK) != 0, "orphan lease released");

    /* empty .rlk: CONTENTION, never broken (LEASE-07) */
    unlink(lease_path);
    unlink(rpath);
    check(write_lease_file(lease_path, "42\n") == 0, "empty rlock lease");
    check(write_lease_file(rpath, "") == 0, "empty rlock write");
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_CONTENTION,
          "empty rlock init");
    check(!ctx.on_device, "empty rlock is contention (software)");
    check(reset_count == resets_before, "empty rlock no RESET");
    check(access(rpath, F_OK) == 0, "empty rlock preserved");
    check(access(lease_path, F_OK) == 0, "empty rlock lease preserved");
    wpu_s1_sha256_abort(&ctx);
    wpu_s1_stream_set_pid_live(NULL);
    unlink(lease_path);
    unlink(rpath);
}

/* LEASE-06: a stale lease recording our own pid (pid slots are reused on
 * Wozix) is stale because the in-process gate proves we do not hold it. */
static void test_self_pid_lease_reclaim(void)
{
    wpu_s1_sha256_ctx ctx;
    uint8_t md[32], expect[32];
    char buf[32];
    unsigned resets_before;

    snprintf(buf, sizeof buf, "%d\n", (int)getpid());
    unlink(lease_path);
    check(write_lease_file(lease_path, buf) == 0, "self lease write");
    wpu_sha256_sw(pattern, 2048, expect);
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK, "self lease reclaimed");
    check(ctx.on_device && lease_pid_is_self(), "self lease ours");
    check(reset_count > resets_before, "self lease RESET");
    check(wpu_s1_sha256_update(&ctx, pattern, 2048) == 0, "self lease upd");
    check(wpu_s1_sha256_finish(&ctx, md) == 0, "self lease finish");
    check(memcmp(md, expect, 32) == 0, "self lease digest");
    check(access(lease_path, F_OK) != 0, "self lease released");
}

/* LEASE-05: open/read failure on an existing lease must be CONTENTION,
 * never stale: a directory at the lease path makes read() fail. */
static void test_unreadable_lease_contention(void)
{
    wpu_s1_sha256_ctx ctx;
    char rpath[160];
    unsigned resets_before;

    snprintf(rpath, sizeof rpath, "%s.rlk", lease_path);
    unlink(lease_path);
    unlink(rpath);
    check(mkdir(lease_path, 0755) == 0, "unreadable lease dir");
    wpu_s1_stream_set_pid_live(simple_live_hook);
    hook_pid = 42;
    hook_live = 1;
    hook_calls = 0;
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_CONTENTION,
          "unreadable lease -> CONTENTION");
    check(!ctx.on_device && ctx.lease_fd == -1,
          "unreadable lease leaves SW ctx");
    check(hook_calls == 0, "unreadable lease never probes liveness");
    check(reset_count == resets_before, "unreadable lease no RESET");
    check(rmdir(lease_path) == 0, "unreadable lease dir removed");
    check(access(rpath, F_OK) != 0, "unreadable lease lock released");
    wpu_s1_stream_set_pid_live(NULL);
}

/* LEASE-05 regression 1: pause a creator after its O_EXCL lease create
 * but before its pid write.  The reclaimer must see the live creator-owned
 * reclaim lock (liveness hook called), get CONTENTION, and leave the empty
 * lease untouched; the creator then writes/readbacks and streams.  Old code
 * had no lock across create, so the reclaimer took .rlk, saw the empty
 * lease as stale, unlinked the creator's live lease and started itself. */
static int cr_ready[2], cr_go[2], cr_resp[2];
static int cr_paused_pid;
static int cr_pause_phase = WPU_S1_HOOK_AFTER_LEASE_CREATE;
static int cr_live_calls;
static int cr_live_hook(int pid)
{
    if (pid == cr_paused_pid) {
        cr_live_calls++;
        return 1;
    }
    return 0;
}
static void cr_pause_hook(int phase)
{
    char b;
    if (phase != cr_pause_phase || (int)getpid() != cr_paused_pid)
        return;
    if (write(cr_ready[1], "P", 1) != 1)
        _exit(7);
    if (read(cr_go[0], &b, 1) != 1)
        _exit(8);
}
static void test_creator_reclaimer_race(void)
{
    pid_t child;
    int status;
    char b, out = 'E';
    wpu_s1_sha256_ctx pctx;
    uint8_t expect[32];
    unsigned resets_before;

    wpu_sha256_sw(pattern, 2048, expect);
    check(pipe(cr_ready) == 0 && pipe(cr_go) == 0 && pipe(cr_resp) == 0,
          "cr pipes");
    unlink(lease_path);
    {
        char rpath[160];
        snprintf(rpath, sizeof rpath, "%s.rlk", lease_path);
        unlink(rpath);
    }
    cr_live_calls = 0;
    child = fork();
    check(child >= 0, "cr fork");
    if (child == 0) {
        wpu_s1_sha256_ctx cctx;
        uint8_t cmd[32];
        cr_paused_pid = (int)getpid();
        cr_pause_phase = WPU_S1_HOOK_AFTER_LEASE_CREATE;
        wpu_s1_stream_set_test_hook(cr_pause_hook);
        close(cr_ready[0]);
        close(cr_go[1]);
        close(cr_resp[0]);
        if (wpu_s1_sha256_init(&cctx) == WPU_OFFLOAD_OK &&
            wpu_s1_sha256_update(&cctx, pattern, 2048) == 0 &&
            wpu_s1_sha256_finish(&cctx, cmd) == 0 &&
            memcmp(cmd, expect, 32) == 0)
            out = 'A';
        (void)!write(cr_resp[1], &out, 1);
        _exit(out == 'A' ? 0 : 9);
    }
    close(cr_ready[1]);
    close(cr_go[0]);
    close(cr_resp[1]);
    cr_paused_pid = (int)child;
    check(read(cr_ready[0], &b, 1) == 1, "cr creator paused after create");
    check(access(lease_path, F_OK) == 0, "cr empty lease exists while paused");
    wpu_s1_stream_set_pid_live(cr_live_hook);
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&pctx) == WPU_OFFLOAD_CONTENTION,
          "cr reclaimer CONTENTION on live lock");
    check(!pctx.on_device && pctx.lease_fd == -1,
          "cr reclaimer stays software");
    check(cr_live_calls >= 1, "cr reclaimer probes lock owner liveness");
    check(reset_count == resets_before, "cr reclaimer no RESET");
    check(access(lease_path, F_OK) == 0, "cr lease not unlinked by reclaimer");
    check(write(cr_go[1], "G", 1) == 1, "cr release creator");
    close(cr_go[1]);
    close(cr_ready[0]);
    check(read(cr_resp[0], &out, 1) == 1, "cr creator result");
    close(cr_resp[0]);
    check(waitpid(child, &status, 0) == child, "cr reap creator");
    check((status & 0x7F) == 0 && ((status >> 8) & 0xFF) == 0,
          "cr creator exit 0");
    check(out == 'A', "cr creator streamed exact digest");
    check(access(lease_path, F_OK) != 0, "cr lease released at finish");
    wpu_s1_stream_set_pid_live(NULL);
    wpu_s1_stream_set_test_hook(NULL);
    unlink(lease_path);
}

/* LEASE-05 regression 2: pause a reclaimer after it reads a pre-existing
 * empty lease.  It holds the reclaim lock; a rival creator must see the
 * live lock owner through the liveness hook and get CONTENTION without
 * unlinking the lease.  The reclaimer then reclaims it with CTRL.RESET. */
static void test_reclaimer_empty_read_race(void)
{
    pid_t child;
    int status;
    char b, out = 'E';
    wpu_s1_sha256_ctx cctx;
    unsigned resets_before;

    check(pipe(cr_ready) == 0 && pipe(cr_go) == 0 && pipe(cr_resp) == 0,
          "er pipes");
    unlink(lease_path);
    {
        char rpath[160];
        snprintf(rpath, sizeof rpath, "%s.rlk", lease_path);
        unlink(rpath);
    }
    check(write_lease_file(lease_path, "") == 0, "er empty lease");
    cr_live_calls = 0;
    child = fork();
    check(child >= 0, "er fork");
    if (child == 0) {
        wpu_s1_sha256_ctx ctx;
        uint8_t md[32], expect[32];
        wpu_sha256_sw(pattern, 2048, expect);
        cr_paused_pid = (int)getpid();
        cr_pause_phase = WPU_S1_HOOK_AFTER_LEASE_READ;
        wpu_s1_stream_set_test_hook(cr_pause_hook);
        close(cr_ready[0]);
        close(cr_go[1]);
        close(cr_resp[0]);
        if (wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK &&
            wpu_s1_sha256_update(&ctx, pattern, 2048) == 0 &&
            wpu_s1_sha256_finish(&ctx, md) == 0 &&
            memcmp(md, expect, 32) == 0)
            out = 'A';
        (void)!write(cr_resp[1], &out, 1);
        _exit(out == 'A' ? 0 : 9);
    }
    close(cr_ready[1]);
    close(cr_go[0]);
    close(cr_resp[1]);
    cr_paused_pid = (int)child;
    check(read(cr_ready[0], &b, 1) == 1, "er reclaimer paused after read");
    check(access(lease_path, F_OK) == 0, "er empty lease still present");
    wpu_s1_stream_set_pid_live(cr_live_hook);
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&cctx) == WPU_OFFLOAD_CONTENTION,
          "er creator CONTENTION on live lock");
    check(!cctx.on_device && cctx.lease_fd == -1, "er creator software");
    check(cr_live_calls >= 1, "er creator probes lock owner liveness");
    check(reset_count == resets_before, "er creator no RESET");
    check(access(lease_path, F_OK) == 0, "er lease not unlinked by creator");
    check(write(cr_go[1], "G", 1) == 1, "er release reclaimer");
    close(cr_go[1]);
    close(cr_ready[0]);
    check(read(cr_resp[0], &out, 1) == 1, "er reclaimer result");
    close(cr_resp[0]);
    check(waitpid(child, &status, 0) == child, "er reap reclaimer");
    check((status & 0x7F) == 0 && ((status >> 8) & 0xFF) == 0,
          "er reclaimer exit 0");
    check(out == 'A', "er reclaimer streamed exact digest");
    check(access(lease_path, F_OK) != 0, "er lease released at finish");
    wpu_s1_stream_set_pid_live(NULL);
    wpu_s1_stream_set_test_hook(NULL);
    unlink(lease_path);
}

/* LEASE-01 regression: A (parent) reads dead pid P; before A unlinks, a
 * rival stream process B tries to acquire. With the reclaim lock B must
 * see CONTENTION (old code: B unlinked/recreated/started, then A deleted B's
 * live lease and RESET the device under it). The hook pauses A's liveness
 * test to run B deterministically. */
static int race_req[2], race_resp[2], race_done[2];
static int race_is_child, race_hook_calls, race_child_result;
static int race_parent_pid;
static const int race_dead_pid = 42;
static int race_live_hook(int pid)
{
    char b = 'R';
    if (race_is_child)
        return pid == race_parent_pid ? 1 : 0;
    if (pid != race_dead_pid)
        return 0;
    if (race_hook_calls++ == 0) {
        if (write(race_req[1], &b, 1) != 1)
            return 0;
        if (read(race_resp[0], &b, 1) == 1)
            race_child_result = (unsigned char)b;
    }
    return 0;
}

static void test_reclaim_rival_race(void)
{
    pid_t child;
    int status;
    char b;
    wpu_s1_sha256_ctx pctx;
    uint8_t md[32], expect[32];
    unsigned resets_before;

    wpu_sha256_sw(pattern, 2048, expect);
    check(pipe(race_req) == 0 && pipe(race_resp) == 0 && pipe(race_done) == 0,
          "race pipes");
    unlink(lease_path);
    check(write_lease_file(lease_path, "42\n") == 0, "race stale lease");
    race_hook_calls = 0;
    race_child_result = 0;
    race_parent_pid = (int)getpid();
    child = fork();
    check(child >= 0, "race fork");
    if (child == 0) {
        wpu_s1_sha256_ctx cctx;
        wpu_offload_status_t st;
        char out;
        race_is_child = 1;
        wpu_s1_stream_set_pid_live(race_live_hook);
        close(race_req[1]);
        close(race_resp[0]);
        close(race_done[1]);
        if (read(race_req[0], &b, 1) != 1)
            _exit(5);
        st = wpu_s1_sha256_init(&cctx);
        out = (st == WPU_OFFLOAD_OK && cctx.on_device) ? 'A' :
              (st == WPU_OFFLOAD_CONTENTION ? 'C' : 'E');
        if (write(race_resp[1], &out, 1) != 1)
            _exit(6);
        (void)!read(race_done[0], &b, 1);
        _exit(0);
    }
    close(race_req[0]);
    close(race_resp[1]);
    close(race_done[0]);
    wpu_s1_stream_set_pid_live(race_live_hook);
    resets_before = reset_count;
    check(wpu_s1_sha256_init(&pctx) == WPU_OFFLOAD_OK, "race parent reclaim ok");
    check(pctx.on_device && lease_pid_is_self(), "race parent owns lease");
    check(reset_count > resets_before, "race parent RESET");
    check(wpu_s1_sha256_update(&pctx, pattern, 2048) == 0, "race parent upd");
    check(wpu_s1_sha256_finish(&pctx, md) == 0, "race parent finish");
    check(memcmp(md, expect, 32) == 0, "race parent digest");
    check(access(lease_path, F_OK) != 0, "race lease released");
    (void)!write(race_done[1], "D", 1);
    close(race_done[1]);
    check(waitpid(child, &status, 0) == child, "race reap child");
    check((status & 0x7F) == 0 && ((status >> 8) & 0xFF) == 0, "race child exit");
    close(race_req[1]);
    close(race_resp[0]);
    check(race_child_result == 'C', "rival got CONTENTION, not a lease");
    wpu_s1_stream_set_pid_live(NULL);
    unlink(lease_path);
}

/* A2-3755 fork safety: a child inheriting a live context is
 * rejected by update/finish and its abort is a no-op; the parent
 * lease and stream survive untouched. */
static void test_fork_child_ctx_rejected(void)
{
    wpu_s1_sha256_ctx ctx;
    wpu_s1_crc32_ctx cctx;
    uint8_t md[32], expect[32];
    uint32_t crc = 0;
    pid_t child;
    int status;

    wpu_sha256_sw(pattern, 1024, expect);
    check(wpu_s1_sha256_init(&ctx) == WPU_OFFLOAD_OK && ctx.on_device,
          "fork-guard sha init");
    check(ctx.owner_pid == (int)getpid(), "fork-guard owner pid recorded");
    check(wpu_s1_sha256_update(&ctx, pattern, 512) == 0, "fork-guard parent upd");
    child = fork();
    check(child >= 0, "fork-guard fork");
    if (child == 0) {
        if (wpu_s1_sha256_update(&ctx, pattern, 512) == 0)
            _exit(2);
        if (!ctx.failed)
            _exit(3);
        if (wpu_s1_sha256_finish(&ctx, md) == 0)
            _exit(4);
        wpu_s1_sha256_abort(&ctx);
        if (access(lease_path, F_OK) != 0)
            _exit(5);   /* child dropped the parent's lease */
        _exit(0);
    }
    check(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
          WEXITSTATUS(status) == 0, "fork-guard child rejected cleanly");
    check(access(lease_path, F_OK) == 0, "fork-guard parent lease survives");
    check(wpu_s1_sha256_update(&ctx, pattern + 512, 512) == 0,
          "fork-guard parent upd2");
    check(wpu_s1_sha256_finish(&ctx, md) == 0, "fork-guard parent finish");
    check(memcmp(md, expect, 32) == 0, "fork-guard parent digest exact");
    check(access(lease_path, F_OK) != 0, "fork-guard parent releases lease");

    check(wpu_s1_crc32_init(&cctx) == WPU_OFFLOAD_OK && cctx.on_device,
          "fork-guard crc init");
    check(cctx.owner_pid == (int)getpid(), "fork-guard crc owner pid");
    child = fork();
    check(child >= 0, "fork-guard crc fork");
    if (child == 0) {
        if (wpu_s1_crc32_update(&cctx, pattern, 512) == 0)
            _exit(2);
        wpu_s1_crc32_abort(&cctx);
        if (access(lease_path, F_OK) != 0)
            _exit(5);
        _exit(0);
    }
    check(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
          WEXITSTATUS(status) == 0, "fork-guard crc child rejected");
    check(wpu_s1_crc32_finish(&cctx, &crc) == 0, "fork-guard crc parent finish");
}

/* A2-3755 midstream fault + failed rewind: explicit -1, never a
 * silently wrong digest (seekable recovery and non-seekable SW
 * routing are covered by test_err_no_stream/test_fd_helpers). */
static void test_failed_rewind_explicit_error(void)
{
    int fd, route = -1;
    uint8_t md[32], expect[32];

    wpu_sha256_sw(pattern, 2048, expect);
    fd = write_tmp(pattern, 2048);
    check(fd >= 0, "rewind-fail tmpfile");
    fake_drop = 1;
    wrap_fail_setseek = 1;
    check(stream_file_sha(fd, md, &route) == -1,
          "rewind-fail returns explicit -1");
    check(access(lease_path, F_OK) != 0, "rewind-fail lease released");
    wrap_fail_setseek = 0;
    fake_drop = 0;
    fake_reset_device();
    check(lseek(fd, 0, SEEK_SET) == 0, "rewind-fail seek restored");
    check(stream_file_sha(fd, md, &route) == 0, "rewind-fail recovery ok");
    check(memcmp(md, expect, 32) == 0, "rewind-fail recovery digest exact");
    close(fd);
}

int main(void)
{
    snprintf(lease_path, sizeof lease_path, "/tmp/wpu-stream-test-%ld.lck",
             (long)getpid());
    unlink(lease_path);
    wpu_s1_stream_set_lease_path(lease_path);
    fill_pattern();
    fake_reset_device();

    test_trace_env();
    test_sha_stream_sizes();
    test_crc_stream_sizes();
    test_fd_helpers();
    test_no_offload();
    test_timeout();
    test_err_no_stream();
    test_read_error_abort();
    test_contention_and_sigkill();
    test_stale_empty_lock_paths();
    test_orphan_reclaim_lock();
    test_self_pid_lease_reclaim();
    test_unreadable_lease_contention();
    test_creator_reclaimer_race();
    test_reclaimer_empty_read_race();
    test_reclaim_rival_race();
    test_fork_child_ctx_rejected();
    test_failed_rewind_explicit_error();

    unlink(lease_path);
    printf("wpu_slot1_stream_host_test: %d checks, %d failures\n",
           checks, fails);
    return fails != 0;
}

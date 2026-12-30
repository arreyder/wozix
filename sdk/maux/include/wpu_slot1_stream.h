/* A2-3696: Wozix SDK Slot-1 WPU streaming API (fast plane $C090-$C09F,
 * firmware/wpu-rp2350 ops 3-8, CAPS bit 0x10) with the A2-3687
 * fd-held multi-process lease (/var/run/wpu-stream.lck) and transparent
 * 65C02 software fallback. 0 kernel bytes.
 *
 * Ownership (docs/architecture/slot1-wpu-streaming-ownership.md):
 *  - init() probes $C090-$C093 == 'W','P',1,caps(WPU_S1F_CAP_STREAM),
 *    gated by maux_offload_enabled() (WOZIX_NO_OFFLOAD=1 /
 *    WOZIX_OFFLOAD=0 force the software route). No probe pass -> init
 *    returns WPU_OFFLOAD_SW with on_device=0, no lease and no
 *    register writes; callers run their own software core over the same
 *    input.
 *  - With a card proven, init() acquires the fd-held O_EXCL lease
 *    (/var/run/wpu-stream.lck, pid written + read back to prove the
 *    path is ours). A live owner (SYS_KSTAT op-2 mask, else kill(pid,0)
 *    liveness) yields WPU_OFFLOAD_CONTENTION and the software route.
 *    Every acquire (fresh or reclaim) holds the O_EXCL <lease>.rlk
 *    reclaim lock across lease create, pid write and path readback.
 *    The reclaim lock records its own owner pid; a dead, empty or
 *    stale-self lock is broken, while a live owner or an unreadable
 *    lock/lease is CONTENTION (software). A dead, empty or stale-self
 *    lease is unlinked and re-acquired under that lock, and the first
 *    START is preceded by CTRL.RESET, which bumps reset_gen so the
 *    abandoned stream can never finalize. Reclaim-lock contention is
 *    WPU_OFFLOAD_CONTENTION (software); a non-EEXIST lease open error
 *    is WPU_OFFLOAD_SW.
 *  - Every hardware op polls STATUS with a bounded per-op budget
 *    (max(4 x modeled polls(len), 512)); timeout or ERR (incl.
 *    ERR_NO_STREAM) fails the context: CTRL.RESET is asserted, the
 *    lease is released, and ctx->failed is set. The context is
 *    hardware-only (no internal software core): callers own the
 *    restart (rewind seekable files and run their software path); no
 *    partial or stale digest is ever returned.
 *  - finish()/abort() release the lease on every path (the kernel
 *    also closes the fd at process teardown, SIGKILL included). Callers
 *    must abort an in-progress context on a read error before
 *    returning; otherwise its lease stays held until process exit.
 *
 * Route reporting for WOZIX_OFFLOAD_TRACE=1 callers: ctx.route is
 * WPU_S1_ROUTE_SLOT1 only when the hardware actually completed the
 * stream; WPU_S1_ROUTE_SW otherwise.
 *
 * Fork safety (A2-3755): init records owner_pid = getpid().  A
 * forked child inheriting this context (and its lease_fd) is
 * rejected by update/finish (failed, SW route) and abort is a
 * no-op there: it can neither drive the hardware nor RESET,
 * close or unlink the parent's lease.  Only the owner pid may
 * operate on or release the lease. */
#ifndef _MAUX_WPU_SLOT1_STREAM_H
#define _MAUX_WPU_SLOT1_STREAM_H

#include <stddef.h>
#include <stdint.h>

#include <wpu.h>        /* wpu_offload_status_t, maux_offload_enabled */

#define WPU_S1_ROUTE_SW     0
#define WPU_S1_ROUTE_SLOT1  1

/* Register offsets from the $C090 slot-1 base (firmware ABI). */
#define WPU_S1_REG_ID0     0x0u
#define WPU_S1_REG_ID1     0x1u
#define WPU_S1_REG_SLOT    0x2u
#define WPU_S1_REG_CAPS    0x3u
#define WPU_S1_REG_STATUS  0x4u
#define WPU_S1_REG_CTRL    0x5u
#define WPU_S1_REG_FIFO    0x6u
#define WPU_S1_REG_OP      0x7u
#define WPU_S1_REG_LENLO   0x8u
#define WPU_S1_REG_LENHI   0x9u
#define WPU_S1_REG_RES0    0xAu
#define WPU_S1_REG_OUTLEN  0xEu

#define WPU_S1_CAP_STREAM  0x10u
#define WPU_S1_STATUS_DONE 0x80u
#define WPU_S1_STATUS_BUSY 0x40u
#define WPU_S1_STATUS_ERR  0x20u
#define WPU_S1_CTRL_START  0x80u
#define WPU_S1_CTRL_RESET  0x01u
#define WPU_S1_ERR_NO_STREAM 5u

#define WPU_S1_OP_SHA256_INIT   3u
#define WPU_S1_OP_SHA256_UPDATE 4u
#define WPU_S1_OP_SHA256_FINAL  5u
#define WPU_S1_OP_CRC32_INIT    6u
#define WPU_S1_OP_CRC32_UPDATE  7u
#define WPU_S1_OP_CRC32_FINAL   8u

#define WPU_S1_STAGE_MAX 4096u   /* staged-byte cap per hardware op */

/* --- trace / probe (guest + host) --- */
int wpu_s1_stream_trace(void);                 /* WOZIX_OFFLOAD_TRACE=1 */
int wpu_s1_stream_probe(void);                 /* 1 = card+stream proven */

#ifdef WPU_S1_HOST_TEST
/* Host-test hooks: alternate lease path, liveness injection and a
 * deterministic pause point inside the lease acquire critical section. */
void wpu_s1_stream_set_lease_path(const char *path);
typedef int (*wpu_s1_pid_live_fn)(int pid);
void wpu_s1_stream_set_pid_live(wpu_s1_pid_live_fn fn);
typedef void (*wpu_s1_test_hook_fn)(int phase);
void wpu_s1_stream_set_test_hook(wpu_s1_test_hook_fn fn);
#define WPU_S1_HOOK_AFTER_LEASE_CREATE 1
#define WPU_S1_HOOK_AFTER_LEASE_READ   2
#endif

/* --- SHA-256 streaming context ---
 * Hardware-only by design (A2-3696 size discipline): the context
 * carries no software core, so a tool with its own optimized SW
 * SHA-256 (sbase cryptsum) pulls only the hardware path.  When
 * route is SW or failed is set, the caller runs its own software
 * core over the same input (files rewind; the RFC section 6
 * contract is the caller's restart, exactly as sha256sum does). */
typedef struct {
    int lease_fd;          /* fd-held lease, -1 when not held */
    int owner_pid;         /* getpid() at init (A2-3755 fork guard) */
    uint8_t on_device;     /* stream lives in the Slot-1 engine */
    uint8_t failed;        /* hardware op failed; caller restarts SW */
    uint8_t route;         /* WPU_S1_ROUTE_* */
} wpu_s1_sha256_ctx;

/* init returns the route's status: OK (slot1), SW (run your own
 * software core), CONTENTION (live lease owner; run software). */
wpu_offload_status_t wpu_s1_sha256_init(wpu_s1_sha256_ctx *ctx);
/* update returns 0 on success (hardware absorbed), -1 when the
 * hardware failed and ctx->failed is set (caller rewinds + SW), or
 * when the context is not on device (caller uses its SW core). */
int wpu_s1_sha256_update(wpu_s1_sha256_ctx *ctx, const uint8_t *buf,
                         size_t len);
/* finish: 0 = md filled from the hardware stream, -1 = failed / no stream. */
int wpu_s1_sha256_finish(wpu_s1_sha256_ctx *ctx, uint8_t md[32]);
void wpu_s1_sha256_abort(wpu_s1_sha256_ctx *ctx);   /* RESET+release */

/* --- CRC-32 streaming context (IEEE, zlib final form) --- */
typedef struct {
    int lease_fd;
    int owner_pid;         /* getpid() at init (A2-3755 fork guard) */
    uint8_t on_device;
    uint8_t failed;
    uint8_t route;
} wpu_s1_crc32_ctx;

wpu_offload_status_t wpu_s1_crc32_init(wpu_s1_crc32_ctx *ctx);
int wpu_s1_crc32_update(wpu_s1_crc32_ctx *ctx, const uint8_t *buf,
                        size_t len);
int wpu_s1_crc32_finish(wpu_s1_crc32_ctx *ctx, uint32_t *out);
void wpu_s1_crc32_abort(wpu_s1_crc32_ctx *ctx);

#ifdef WPU_S1_HOST_TEST
uint8_t wpu_s1s_reg_read(unsigned reg);
void wpu_s1s_reg_write(unsigned reg, uint8_t val);
#endif

#endif

/* maux SDK: <pthread_wait.h> — fiber-aware I/O readiness (GH #75, A2-4082).
 *
 * Opt-in layer over the cooperative <pthread.h> runtime. It lives in its
 * own libmaux.a member (pthread_wait.o): programs that never call these
 * functions link 0 extra bytes, and the resident kernel is unchanged
 * (only SYS_POLL / maux_poll and maux_tick are used).
 *
 * Semantics:
 *   - Only the calling fiber parks. While any other fiber is runnable
 *     and not parked, a waiter rechecks its own readiness once per
 *     round-robin turn with a non-blocking maux_poll(mask, now), so a
 *     continuously runnable peer cannot starve pending I/O and the peer
 *     keeps running.
 *   - When every live fiber is parked here, the last one to park
 *     aggregates all fd masks and sleeps the process in ONE
 *     maux_poll(mask, nearest_deadline). Nearest deadline covers both
 *     timeouts and device-probe intervals. No busy spin.
 *   - Deadlines are absolute 32-bit 60 Hz ticks compared wrap-safe:
 *     reached iff (int32_t)(now - deadline) >= 0.
 *   - Device completions that are NOT SYS_POLL-pollable (WPU, CoGS, ...)
 *     use pthread_wait_probe(): a caller callback probed at most once
 *     per interval_ticks; device ABI never enters the scheduler.
 *   - errno is per fiber (saved/restored by the pthread switch).
 *
 * Return values: > 0 ready (fd: kernel ready mask bit set => events;
 * probe: callback value), 0 deadline reached (errno = ETIMEDOUT),
 * -1 error with errno (EINVAL bad fd/args, EBADF fd closed/reused
 * invalid while parked, probe < 0 => its errno is kept).
 * A ready result is a hint: nonblocking I/O must still recheck and on
 * EAGAIN re-wait with the SAME absolute deadline (_until variants) so
 * spurious readiness never burns or extends the deadline. */
#ifndef _MAUX_PTHREAD_WAIT_H
#define _MAUX_PTHREAD_WAIT_H

#include <stdint.h>

#define PTHREAD_WAIT_IN   0x01
#define PTHREAD_WAIT_OUT  0x04
#define PTHREAD_WAIT_FOREVER 0xFFFFFFFFul  /* timeout_ticks: no deadline */

typedef int (*pthread_probe_fn)(void *ctx); /* >0 done, 0 pending, <0 err */

int pthread_wait_fd(int fd, unsigned char events, uint32_t timeout_ticks);
int pthread_wait_fd_until(int fd, unsigned char events, uint32_t deadline,
                          unsigned char has_deadline);
int pthread_wait_probe(pthread_probe_fn probe, void *ctx,
                       unsigned interval_ticks, uint32_t timeout_ticks);
/* Wake parked fibers early (e.g. after closing/resetting a device):
 * every parked waiter rechecks on its next turn. */
void pthread_wait_kick(void);
uint32_t pthread_wait_now(void);
int pthread_wait_deadline_reached(uint32_t now, uint32_t deadline);

/* Counters for tests/benchmarks. */
extern unsigned long pthread_wait_idle_sleeps;  /* aggregated maux_poll */
extern unsigned long pthread_wait_rechecks;     /* per-turn readiness */

#endif

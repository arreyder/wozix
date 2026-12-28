/* maux SDK: <pthread.h> — experimental cooperative threads (A2-1621/1622).
 *
 * Phase 1+2, SDK-only: 0 kernel bytes. Threads share the process
 * RamWorks bank, zero page and page 1; a switch exchanges the
 * 32-byte TCB fields below (hardware SP byte, LLVM-MOS soft-stack
 * pointer __rc0/__rc1, per-thread errno, TLS pointer) plus the
 * live hardware-stack slice — never a full page-1 copy.
 *
 * `errno` stays the standard global cell (the exact symbol libmaux
 * syscalls write); the thread switch saves/restores it per thread
 * (A2-3978), so each fiber observes its own errno value. Programs
 * that never include this header pay 0 bytes: libmaux.a members are
 * pulled only when referenced.
 *
 * Scheduling is cooperative round-robin: a thread runs until it
 * calls pthread_yield(), blocks in pthread_mutex_lock()/
 * pthread_cond_wait()/pthread_join() (all spin-yield), or exits.
 * There is no preemption (Phase 3) and no priority.
 */
#ifndef _MAUX_PTHREAD_H
#define _MAUX_PTHREAD_H

/* Opaque on purpose: the layout is in pthread.c (Step 0 spec §4). */
typedef struct pthread_tcb *pthread_t;
typedef void *(*pthread_start_fn)(void *arg);

#define PTHREAD_ONCE_INIT 0
#define PTHREAD_MUTEX_INITIALIZER { 0, { 0, 0, 0 } }
#define PTHREAD_COND_INITIALIZER { 0, 0 }

typedef struct {
    unsigned char locked;   /* 0 free, 1 held */
    unsigned char pad[3];
} pthread_mutex_t;

typedef struct {
    unsigned short generation; /* bumped by signal/broadcast */
    unsigned short pad;
} pthread_cond_t;

/* POSIX error numbers returned directly (not via errno). */
#define PTHREAD_CREATE_FAILED 1
#define PTHREAD_DEADLOCK      2
#define PTHREAD_MAX_THREADS   4

int pthread_create(pthread_t *thread, const void *attr,
                   pthread_start_fn start, void *arg);
int pthread_join(pthread_t thread, void **retval);
void pthread_exit(void *retval) __attribute__((noreturn));
int pthread_yield(void);
pthread_t pthread_self(void);

/* Per-thread errno: the standard global `errno` (<errno.h>), saved
 * and restored around every context switch by pthread.c. There is
 * deliberately no remapping macro here (A2-3978): a macro cell would
 * diverge from the symbol libmaux syscalls actually write. */

int pthread_mutex_init(pthread_mutex_t *mutex, const void *attr);
int pthread_mutex_lock(pthread_mutex_t *mutex);
int pthread_mutex_trylock(pthread_mutex_t *mutex);
int pthread_mutex_unlock(pthread_mutex_t *mutex);
int pthread_mutex_destroy(pthread_mutex_t *mutex);

int pthread_cond_init(pthread_cond_t *cond, const void *attr);
int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex);
int pthread_cond_signal(pthread_cond_t *cond);
int pthread_cond_broadcast(pthread_cond_t *cond);
int pthread_cond_destroy(pthread_cond_t *cond);

/* A2-3938: non-spinning wait. Waits (mutex/cond/join) spin-yield a
 * few times, then sleep the process in maux_poll(0, deadline)
 * (SYS_POLL, 0 kernel bytes) instead of burning 65C02 cycles.
 * Counters are wait-path totals for benchmarks/tests. */
extern unsigned long pthread_spin_yields;
extern unsigned long pthread_poll_sleeps;
int pthread_sleep_ticks(unsigned ticks); /* 60 Hz ticks; 0 = poll-sleep once */

#endif
